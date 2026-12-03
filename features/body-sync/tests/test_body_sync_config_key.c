#include <string.h>

#include "coop_test_world.h"
#include "features/body_sync/body_sync.h"
#include "sync_wire_key.h"
#include "unity.h"

/* body_sync_config_key in coop's build_key: a guest whose seam differs from the host's in any
   field the key covers is refused BUILD at the handshake, before any state reaches either side. */

void setUp(void) {}
void tearDown(void) {}

static coop_world_t world;

static body_sync_config_t base_config(void) {
    body_sync_config_t c = {.seats = 2, .tick_hz = 60, .max_speed = 30.0f, .max_spin = 40.0f, .authority = BODY_SYNC_AUTHORITY_HOST};
    const float lo[3] = {-50.0f, -5.0f, -50.0f}, hi[3] = {50.0f, 30.0f, 50.0f};
    memcpy(c.bounds_min, lo, sizeof(lo));
    memcpy(c.bounds_max, hi, sizeof(hi));
    return c;
}

/* The host sends a state to every seated guest each tick: a guest that got through would hear it. */
static void send_states(void *context, coop_world_t *w, int side) {
    (void)context;
    if (side != COOP_WORLD_HOST) {
        return;
    }
    for (uint8_t seat = 1; seat < 4; seat++) {
        if (coop_session_seated(w->host, seat)) {
            const uint8_t byte = 7;
            coop_session_send_state(w->host, seat, &byte, 1, NULL);
        }
    }
}

static bool logged(const coop_log_t *log, coop_event_type_t type, uint32_t *reason) {
    uint32_t kept = log->count < COOP_WORLD_LOG ? log->count : COOP_WORLD_LOG;
    for (uint32_t i = 0; i < kept; i++) {
        if (log->items[i].event.type == type) {
            if (reason) {
                *reason = log->items[i].event.reason;
            }
            return true;
        }
    }
    return false;
}

/* A host on `host_key` and one guest on `guest_key`: true when the guest was refused BUILD and no
   state went either way; false when it took the host's states. Anything else fails. */
static bool refused(uint64_t host_key, uint64_t guest_key) {
    coop_world_open(&world, 5, 2, NULL);
    world.on_tick = send_states;
    coop_side_config_t host = {.seats = 3, .build_key = host_key, .baseline_max = 4096};
    coop_world_host(&world, &host);
    coop_side_config_t guest = {.identity = 9, .player_key = 1, .build_key = guest_key, .baseline_max = 4096};
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 0.5);
    uint32_t reason = 0;
    const bool closed = logged(&world.guest_log[0], COOP_EVENT_CLOSED, &reason);
    const bool states = logged(&world.guest_log[0], COOP_EVENT_STATE, NULL) || logged(&world.host_log, COOP_EVENT_STATE, NULL);
    const bool joined = logged(&world.host_log, COOP_EVENT_SEAT_JOINED, NULL);
    coop_world_close(&world);
    if (closed) {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(COOP_CLOSE_BUILD, reason, "refused for another reason than the build");
        TEST_ASSERT_FALSE_MESSAGE(states || joined, "a state or a seat went through before the refusal");
        return true;
    }
    TEST_ASSERT_TRUE_MESSAGE(states, "an equal build was neither refused nor heard");
    return false;
}

static void expect_refused(const body_sync_config_t *moved) {
    const body_sync_config_t base = base_config();
    TEST_ASSERT_TRUE_MESSAGE(body_sync_config_key(&base) != body_sync_config_key(moved), "a key field that leaves the key alone");
    TEST_ASSERT_TRUE(refused(body_sync_config_key(&base), body_sync_config_key(moved)));
}

static void test_an_equal_config_is_seated(void) {
    const body_sync_config_t a = base_config();
    body_sync_config_t b = base_config();
    b.seat = 1;
    b.seats = 4;
    b.state_budget = 600;
    b.character_category = 0x10;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_config_key(&a) == body_sync_config_key(&b), "an endpoint's own field moved the key");
    TEST_ASSERT_FALSE(refused(body_sync_config_key(&a), body_sync_config_key(&b)));
}

/* A limit written -0.0 on one side and 0.0 on the other is one limit. */
static void test_a_signed_zero_is_zero(void) {
    body_sync_config_t a = base_config(), b = base_config();
    a.bounds_max[1] = 0.0f;
    b.bounds_max[1] = -0.0f;
    TEST_ASSERT_TRUE(body_sync_config_key(&a) == body_sync_config_key(&b));
}

static void test_another_tick_rate_is_refused(void) {
    body_sync_config_t c = base_config();
    c.tick_hz = 30;
    expect_refused(&c);
}

static void test_another_authority_mode_is_refused(void) {
    body_sync_config_t c = base_config();
    c.authority = (body_sync_authority_mode_t)1;
    expect_refused(&c);
}

static void test_another_box_is_refused(void) {
    for (int axis = 0; axis < 3; axis++) {
        body_sync_config_t lo = base_config(), hi = base_config();
        lo.bounds_min[axis] -= 1.0f;
        hi.bounds_max[axis] += 1.0f;
        expect_refused(&lo);
        expect_refused(&hi);
    }
}

static void test_another_speed_limit_is_refused(void) {
    body_sync_config_t c = base_config();
    c.max_speed += 1.0f;
    expect_refused(&c);
}

static void test_another_spin_limit_is_refused(void) {
    body_sync_config_t c = base_config();
    c.max_spin += 1.0f;
    expect_refused(&c);
}

/* The layout versions are this build's constants: a build with any one of them moved. */
static void test_another_wire_version_is_refused(void) {
    const body_sync_config_t base = base_config();
    sync_key_fields_t k = sync_key_fields_now();
    k.tick_hz = base.tick_hz;
    k.authority = (uint32_t)base.authority;
    memcpy(k.bounds_min, base.bounds_min, sizeof(k.bounds_min));
    memcpy(k.bounds_max, base.bounds_max, sizeof(k.bounds_max));
    k.max_speed = base.max_speed;
    k.max_spin = base.max_spin;
    const uint64_t key = body_sync_config_key(&base);
    TEST_ASSERT_TRUE_MESSAGE(sync_config_key_of(&k) == key, "the key is not its fields' mix");
    uint32_t *versions[] = {&k.state_protocol, &k.record_format, &k.table_version};
    for (int i = 0; i < 3; i++) {
        (*versions[i])++;
        const uint64_t moved = sync_config_key_of(&k);
        (*versions[i])--;
        TEST_ASSERT_TRUE_MESSAGE(moved != key, "a layout version that leaves the key alone");
        TEST_ASSERT_TRUE(refused(key, moved));
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_an_equal_config_is_seated);
    RUN_TEST(test_a_signed_zero_is_zero);
    RUN_TEST(test_another_tick_rate_is_refused);
    RUN_TEST(test_another_authority_mode_is_refused);
    RUN_TEST(test_another_box_is_refused);
    RUN_TEST(test_another_speed_limit_is_refused);
    RUN_TEST(test_another_spin_limit_is_refused);
    RUN_TEST(test_another_wire_version_is_refused);
    return UNITY_END();
}
