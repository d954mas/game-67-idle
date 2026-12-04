#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync.h"
#include "stub_wire.h"
#include "sync_codec.h"
#include "box3d/constants.h"
#include "sync_policy.h"
#include "sync_playback.h"
#include "sync_sender.h"
#include "body_sync_core.h"
#include "unity.h"

/* The seam's spans in ticks at the tests' 60 Hz. */
#define DELAY ((int)sync_ticks_of(SYNC_PLAYBACK_DELAY_S, 60u))
#define FREEZE ((int)sync_ticks_of(SYNC_FREEZE_S, 60u))

/* The real seam with Box3D on three endpoints, every state packet's fate answered at once:
   records with their blocks, take-overs from the receiver, and untrusted bytes through apply,
   step and collect. */

enum { BODIES = 40, SEATS = 3, GUEST = 1, OTHER = 2 };

typedef struct side {
    b3WorldId world;
    b3BodyId bodies[BODIES];
    body_sync_t *sync;
    uint8_t seat;
    uint32_t numbers[SEATS];
} side_t;

static side_t host, guest, other;
static uint8_t packet[1500];
static uint32_t tick_no = 100;
static int box3d_asserts;
static float max_speed = 100.0f; /* a test may rebuild the sides with another */
static float max_spin = 200.0f;
static uint64_t character_category = 0; /* for the tests that rebuild with one */
static body_sync_authority_mode_t authority_mode = BODY_SYNC_AUTHORITY_HOST;
/* Velocities a test holds on bodies of a side, set after its apply as a game would. */
typedef struct drive {
    struct side *side;
    uint32_t body;
    b3Vec3 v;
} drive_t;
static drive_t drives[4];
static uint32_t drive_count;
static bool lose_guest_fates; /* the guest's packets arrive, but it hears each lost */
static const body_sync_id_t ID0 = 1u << 16;

static int count_assert(const char *condition, const char *file, int line) {
    (void)condition;
    (void)file;
    (void)line;
    box3d_asserts++;
    return 0;
}

static void build(side_t *s, uint8_t seat) {
    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = (b3Vec3){0.0f, -12.0f, 0.0f};
    s->world = b3CreateWorld(&def);
    s->seat = seat;
    memset(s->numbers, 0, sizeof(s->numbers));
    b3BodyDef floor = b3DefaultBodyDef();
    floor.position = (b3Vec3){0.0f, -0.5f, 0.0f};
    b3BodyId ground = b3CreateBody(s->world, &floor);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull slab = b3MakeBoxHull(39.0f, 0.5f, 39.0f);
    b3CreateHullShape(ground, &shape, &slab.base);
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    shape.enableContactEvents = true;
    body_sync_config_t config = {.world = s->world,
                                 .seat = seat,
                                 .seats = SEATS,
                                 .tick_hz = 60,
                                 .bounds_min = {-40.0f, -15.0f, -40.0f},
                                 .bounds_max = {40.0f, 50.0f, 40.0f},
                                 .max_speed = max_speed,
                                 .character_category = character_category,
                                 .authority = authority_mode,
                                 .max_spin = max_spin};
    s->sync = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(s->sync);
    for (uint32_t i = 0; i < BODIES; i++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.type = b3_dynamicBody;
        d.position = (b3Vec3){(float)(i % 8) * 1.0f, 0.2f, (float)(i / 8) * 1.0f};
        s->bodies[i] = b3CreateBody(s->world, &d);
        b3CreateHullShape(s->bodies[i], &shape, &cube.base);
        /* The last body is a character: sent every packet whatever it does. */
        body_sync_bind_t bind = {.body = s->bodies[i], .body_class = i == BODIES - 1 ? BODY_SYNC_CLASS_CHARACTER : i == BODIES - 2 ? BODY_SYNC_CLASS_HEAVY : BODY_SYNC_CLASS_LIGHT,
                                 .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(s->sync, body_sync_id_make(i, 1), &bind));
    }
}

static uint8_t forge_flags; /* the flags a forged record carries */
static uint32_t guest_tick_offset; /* added to the tick the guest hears the host's states at: a clock jump */

void setUp(void) {
    b3SetAssertFcn(count_assert);
    box3d_asserts = 0;
    drive_count = 0;
    guest_tick_offset = 0;
    forge_flags = 0;
    lose_guest_fates = false;
    build(&host, BODY_SYNC_SEAT_HOST);
    build(&guest, GUEST);
    build(&other, OTHER);
    body_sync_seat_joined(host.sync, GUEST);
    body_sync_seat_joined(host.sync, OTHER);
    body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    body_sync_seat_joined(other.sync, BODY_SYNC_SEAT_HOST);
}

void tearDown(void) {
    side_t *sides[] = {&host, &guest, &other};
    for (int i = 0; i < 3; i++) {
        body_sync_destroy(sides[i]->sync);
        b3DestroyWorld(sides[i]->world);
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, box3d_asserts, "the seam handed Box3D something it asserts on");
}

/* The tick's one packet, delivered, its fate answered at once. */
/* Packet fates come back this many ticks after the send (a link's round trip); 0 at once. */
static uint32_t fate_delay = 0;
static struct {
    side_t *from;
    uint8_t seat;
    uint32_t number;
    uint32_t due;
} fates[256];
static uint32_t fate_count;

static void state(side_t *from, side_t *to) {
    uint32_t size = 0;
    for (uint32_t i = 0; i < fate_count;) {
        if (fates[i].from == from && fates[i].seat == to->seat && fates[i].due <= tick_no) {
            body_sync_resolve(from->sync, fates[i].seat, fates[i].number, true);
            fates[i] = fates[--fate_count];
        } else {
            i++;
        }
    }
    if (body_sync_write_state(from->sync, to->seat, packet, 1200, &size)) {
        TEST_ASSERT_TRUE(size <= 1000);
        uint32_t at = tick_no + (from == &host && to == &guest ? guest_tick_offset : 0u);
        TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_OK, body_sync_receive_state(to->sync, from->seat, at, packet, size), body_sync_last_error(to->sync));
        uint32_t n = from->numbers[to->seat]++;
        body_sync_state_sent(from->sync, to->seat, n);
        if (fate_delay == 0 || fate_count == 256) {
            body_sync_resolve(from->sync, to->seat, n, !(lose_guest_fates && from == &guest));
        } else {
            fates[fate_count].from = from;
            fates[fate_count].seat = to->seat;
            fates[fate_count].number = n;
            fates[fate_count].due = tick_no + fate_delay;
            fate_count++;
        }
    }
    TEST_ASSERT_FALSE(body_sync_write_state(from->sync, to->seat, packet, 1200, &size)); /* one a tick */
}

static void records(side_t *from, side_t *to) {
    uint32_t size = 0;
    while (body_sync_peek_record(from->sync, to->seat, packet, sizeof(packet), &size)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(to->sync, from->seat, tick_no, packet, size));
        body_sync_pop_record(from->sync, to->seat);
    }
}

static void step(side_t *s) {
    body_sync_apply(s->sync, tick_no);
    for (uint32_t k = 0; k < drive_count; k++) {
        if (drives[k].side == s) {
            b3Body_SetLinearVelocity(s->bodies[drives[k].body], drives[k].v);
        }
    }
    b3World_Step(s->world, 1.0f / 60.0f, 4);
    body_sync_collect(s->sync, tick_no);
}

static void tick_all(void) {
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    records(&host, &guest);
    records(&host, &other);
    records(&guest, &host);
    records(&other, &host);
}

static void grant(side_t *g, body_sync_id_t id, body_sync_hold_t hold) {
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(g->sync, id, hold));
    records(g, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &guest);
    records(&host, &other);
}

static float speed_of(b3BodyId body) {
    b3Vec3 v = b3Body_GetLinearVelocity(body);
    return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
}

static float apart(b3BodyId a, b3BodyId b) {
    b3Vec3 p = b3Body_GetPosition(a), q = b3Body_GetPosition(b);
    return sqrtf((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
}

static float apart_from(b3BodyId body, b3Vec3 q) {
    b3Vec3 p = b3Body_GetPosition(body);
    return sqrtf((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
}

/* At rest the worlds agree to the precise grid, and a quiet world sends nothing. */
static void test_worlds_at_rest_agree_and_go_quiet(void) {
    b3Body_SetLinearVelocity(host.bodies[3], (b3Vec3){2.0f, 3.0f, 0.0f});
    for (int i = 0; i < 240; i++) {
        tick_all();
    }
    for (uint32_t i = 0; i < BODIES; i++) {
        TEST_ASSERT_FALSE(b3Body_IsAwake(host.bodies[i]));
        TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[i], guest.bodies[i]) <= 0.5f * SYNC_SIM_POSITION_STEP * 1.8f, "a copy at rest is off the host's pose");
        TEST_ASSERT_TRUE(apart(host.bodies[i], other.bodies[i]) <= 0.5f * SYNC_SIM_POSITION_STEP * 1.8f);
    }
    /* A quiet world sends the character every packet and each resting body once per refresh:
       never a moving record, never a body twice in one refresh. */
    const sync_limits_t limits = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &limits));
    const uint32_t refresh = (uint32_t)(SYNC_REFRESH_S * 60.0);
    uint32_t seen[BODIES] = {0};
    for (uint32_t k = 0; k < refresh; k++) {
        tick_no++;
        step(&host);
        uint32_t size = 0, count = 0;
        if (!body_sync_write_state(host.sync, GUEST, packet, 1200, &size)) {
            continue;
        }
        TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, packet, size, got, BODY_SYNC_BODIES_MAX, &count, NULL, 0));
        for (uint32_t r = 0; r < count; r++) {
            TEST_ASSERT_TRUE(got[r].slot < BODIES);
            TEST_ASSERT_TRUE_MESSAGE(got[r].slot == BODIES - 1 || got[r].at_rest, "a world at rest sent a moving record");
            seen[got[r].slot]++;
        }
        uint32_t number = host.numbers[GUEST]++;
        body_sync_state_sent(host.sync, GUEST, number);
        body_sync_resolve(host.sync, GUEST, number, true);
    }
    for (uint32_t i = 0; i + 1 < BODIES; i++) {
        TEST_ASSERT_TRUE_MESSAGE(seen[i] >= 1 && seen[i] <= 2, "a resting body missed its refresh or went more often");
    }
    TEST_ASSERT_TRUE(seen[BODIES - 1] >= refresh - 1);
    body_sync_traffic_t t;
    TEST_ASSERT_TRUE(body_sync_traffic(host.sync, GUEST, &t));
    TEST_ASSERT_TRUE(t.sent_bytes[BODY_SYNC_TRAFFIC_COPY] > 0 && t.sent_bytes[BODY_SYNC_TRAFFIC_SIM] > 0);
}

/* A granted guest's poses count once it has declared the new number; a release hands the body
   back with the guest's velocity. */
static void test_a_guests_body_comes_back_moving(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){3.0f, 2.0f, 3.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){8.0f, 0.0f, 0.0f});
    for (int i = 0; i < DELAY + 2; i++) {
        tick_all();
    }
    /* The copy trails the owner by its playback delay; the other guest plays the host's copy,
       so by two. */
    const float lag = 8.0f * (float)DELAY / 60.0f;
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) < 0.5f + lag, "the host did not take the guest's poses");
    for (int i = 0; i < DELAY + 1; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[0], guest.bodies[0]) < 1.0f + 2.0f * lag, "the host did not relay the guest's body");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    tick_no++;
    step(&host);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_TRUE_MESSAGE(speed_of(host.bodies[0]) > 4.0f, "the body lost its velocity at the handover");
}

/* A guest lets its flight go in mid-air and the host does not hear of it for 20 ticks, while her
   character's states go on: playback passes the flight's newest state, waits, and freezes past
   its freeze span. The host's copy flies on its own motion throughout, as the body did; driven
   back to the frozen pose it would turn round toward where it was. The host's velocity along the
   throw at the end, `planted` with the frozen flight driven. */
static void throw_and_release_unheard(uint32_t ticks) {
    const body_sync_id_t flyer = body_sync_id_make(9, 1);
    tick_all();
    grant(&guest, body_sync_id_make(BODIES - 1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){1.0f, 2.0f, 1.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[9], (b3Vec3){6.0f, 4.0f, 0.0f});
    grant(&guest, flyer, BODY_SYNC_HOLD_UNTIL_SETTLED); /* thrown up and along, over the others */
    for (int k = 0; k < 4; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[9], guest.bodies[9]) < 0.5f, "the host did not play the flight");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, flyer));
    for (uint32_t k = 0; k < ticks; k++) {
        tick_no++;
        step(&host);
        step(&guest);
        state(&host, &guest);
        state(&guest, &host);
        records(&host, &guest);
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(host.sync, flyer), "the release reached the host: the case is not met");
}

/* A flight whose release the host hears 45 ticks late: the host's copy has coasted, falling, and
   flies faster than it was thrown (7.2 m/s; about 8.4 m/s by then). The take-back takes off only
   the correction the copy carried, next to nothing here, and keeps what it gained. */
static void test_a_flight_taken_back_late_keeps_the_speed_it_gained_falling(void) {
    const body_sync_id_t flyer = body_sync_id_make(9, 1);
    throw_and_release_unheard(45);
    float before = speed_of(host.bodies[9]);
    TEST_ASSERT_TRUE_MESSAGE(before > 7.4f, "the copy did not fall faster than its throw: the case is not met");
    records(&guest, &host);
    tick_no++;
    step(&host);
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(host.sync, flyer), "the host did not take the flight back");
    float after = speed_of(host.bodies[9]);
    char what[96];
    snprintf(what, sizeof(what), "the take-back changed the flight's speed from %.2f to %.2f m/s", (double)before, (double)after);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(after - before) < 0.5f, what);
}

static float flight_unheard_for_20_ticks(void) {
    throw_and_release_unheard(20);
    return b3Body_GetLinearVelocity(host.bodies[9]).x;
}

static void test_a_frozen_flight_goes_on_its_own_motion(void) {
    float on = flight_unheard_for_20_ticks();
    TEST_ASSERT_TRUE_MESSAGE(on > 5.0f, "the host's copy of a frozen flight lost its motion");
}

/* A pose written under an old grant is rejected after a revoke and a re-grant. */
static void test_a_pose_of_an_old_grant_is_rejected(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){5.0f, 5.0f, 5.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){4.0f, 0.0f, 0.0f}); /* due every tick */
    tick_no++;
    step(&guest);
    uint32_t old_size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, 1200, &old_size));
    uint8_t old[1200];
    memcpy(old, packet, old_size);
    body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_traffic_t t0, t1;
    body_sync_traffic(host.sync, GUEST, &t0);
    body_sync_receive_state(host.sync, GUEST, tick_no, old, old_size);
    body_sync_traffic(host.sync, GUEST, &t1);
    TEST_ASSERT_TRUE(t1.rejected > t0.rejected);
}

/* Becoming local continues the last owner's flags and holder; the type is the hold's, never the
   last owner's. */
static void test_flags_and_holder_move_with_authority_and_the_hold_sets_the_type(void) {
    tick_all();
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    body_sync_set_flags(host.sync, ID0, 5);
    for (int i = 0; i < DELAY + 2; i++) { /* a copy's flags are its playback time's */
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(5, body_sync_flags(guest.sync, ID0));
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_apply(guest.sync, tick_no);
    TEST_ASSERT_EQUAL_UINT8(5, body_sync_flags(guest.sync, ID0));
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(guest.bodies[0]), "the grant handed over a type nobody holds it by");
    b3Body_SetType(guest.bodies[0], b3_kinematicBody); /* she carries it; the host takes it back with no holder */
    body_sync_set_flags(guest.sync, ID0, 3);
    body_sync_set_holder(guest.sync, ID0, body_sync_id_make(39, 1));
    tick_all();
    tick_all();
    body_sync_authority_t a;
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT32(body_sync_id_make(39, 1), a.holder);
    body_sync_set_holder(guest.sync, ID0, BODY_SYNC_ID_NONE);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(host.sync, ID0));
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
}

/* Motion locks travel with the state: a grant continues the last owner's, not this side's. */
static void test_locks_follow_the_last_owner(void) {
    const b3MotionLocks locked = {.angularX = true, .angularY = true, .angularZ = true};
    b3Body_SetMotionLocks(host.bodies[0], locked);
    b3Body_SetMotionLocks(guest.bodies[0], locked);
    tick_all();
    b3MotionLocks l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_FALSE(l.angularX || l.angularY || l.angularZ); /* a copy turns freely */
    b3Body_SetMotionLocks(host.bodies[0], (b3MotionLocks){0});
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_FALSE(l.angularX || l.angularY || l.angularZ);
    b3Body_SetMotionLocks(guest.bodies[0], locked);
    tick_all();
    body_sync_seat_left(host.sync, GUEST);
    tick_no++;
    step(&host);
    l = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_TRUE(l.angularX && l.angularY && l.angularZ);
}

/* Untrusted bytes through both receive calls, with apply, step and collect after them: FORMAT
   or OK, never a Box3D assert, never a body outside the box. */
/* Bit flips on a host packet to the other guest that relays a guest's body with its origin
   and data bytes, through apply, a step and collect. */
static void fuzz_relayed(void) {
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    const uint8_t bytes[BODY_SYNC_DATA_MAX] = {9, 8, 7, 6, 5, 4, 3, 2};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(guest.sync, ID0, bytes, sizeof(bytes)));
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 2.0f, 0.0f});
        tick_all();
    }
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 2.0f, 0.0f});
    tick_no++;
    step(&guest);
    state(&guest, &host);
    step(&host);
    uint32_t size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, OTHER, packet, 1200, &size));
    uint8_t valid[1200], buffer[1200];
    memcpy(valid, packet, size);
    uint64_t seed = 0xFACE;
    for (int i = 0; i < 20000; i++) {
        memcpy(buffer, valid, size);
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t flips = 1 + (uint32_t)((seed >> 60) % 4u);
        for (uint32_t f = 0; f < flips; f++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[(seed >> 33) % size] ^= (uint8_t)(1u << ((seed >> 20) % 8));
        }
        body_sync_result_t r = body_sync_receive_state(other.sync, BODY_SYNC_SEAT_HOST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (i % 16 == 0) {
            step(&other);
        }
    }
    tick_no += 20000u;
}

static void test_receive_fuzz(void) {
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    fuzz_relayed();
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){3.0f, 4.0f, 0.0f});
    tick_no++;
    step(&host);
    uint32_t size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, packet, 1200, &size));
    uint8_t valid[1200], buffer[1300];
    memcpy(valid, packet, size);
    for (uint32_t cut = 0; cut < size; cut++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, valid, cut));
    }
    uint64_t seed = 0x5EED;
    for (int i = 0; i < 20000; i++) {
        memcpy(buffer, valid, size);
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t flips = 1 + (uint32_t)((seed >> 60) % 4u);
        for (uint32_t f = 0; f < flips; f++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[(seed >> 33) % size] ^= (uint8_t)(1u << ((seed >> 20) % 8));
        }
        body_sync_result_t r = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        r = body_sync_receive_state(host.sync, GUEST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (i % 16 == 0) {
            step(&guest);
            step(&host);
        }
    }
    for (int i = 0; i < 20000; i++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t n = (uint32_t)((seed >> 33) % sizeof(buffer));
        for (uint32_t k = 0; k < n; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[k] = (uint8_t)(seed >> 56);
        }
        body_sync_result_t r = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 30000u + (uint32_t)i, buffer, n);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        r = body_sync_receive_record(guest.sync, BODY_SYNC_SEAT_HOST, 3, buffer, n % 16);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        r = body_sync_receive_record(host.sync, GUEST, 3, buffer, n % 16);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (i % 16 == 0) {
            step(&guest);
            step(&host);
        }
    }
    for (uint32_t i = 0; i < BODIES; i++) {
        b3Vec3 p = b3Body_GetPosition(guest.bodies[i]);
        TEST_ASSERT_TRUE(isfinite(p.x) && isfinite(p.y) && isfinite(p.z));
        TEST_ASSERT_TRUE(fabsf(p.x) <= 41.0f && fabsf(p.z) <= 41.0f && p.y >= -16.0f && p.y <= 51.0f);
    }
}

/* Limits the wire cannot carry refuse create. */
static void test_create_refuses_limits_too_wide_for_the_wire(void) {
    body_sync_config_t config = {.world = host.world, .seat = 0, .seats = 2, .tick_hz = 60, .bounds_min = {-5000.0f, -1.0f, -1.0f},
                                 .bounds_max = {5000.0f, 1.0f, 1.0f}, .max_speed = 10.0f, .max_spin = 10.0f};
    TEST_ASSERT_NULL(body_sync_create(&config));
    config.bounds_min[0] = -100.0f;
    config.bounds_max[0] = 100.0f;
    body_sync_t *ok = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(ok);
    body_sync_destroy(ok);
    config.state_budget = 60; /* two seats: no room for a record after the characters */
    TEST_ASSERT_NULL(body_sync_create(&config));
    config.state_budget = 1000;
    ok = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(ok);
    body_sync_destroy(ok);
}

/* A carried body and a character move with velocity zero (teleported each step), yet they go
   out every tick; a guest's flags reach the other guest through the host. */
static void test_carried_bodies_characters_and_relayed_flags(void) {
    tick_all();
    tick_all();
    body_sync_set_holder(host.sync, body_sync_id_make(6, 1), body_sync_id_make(39, 1));
    for (int i = 0; i < 12 + DELAY; i++) {
        float x = 2.0f + 0.05f * (float)i;
        b3Body_SetTransform(host.bodies[6], (b3Vec3){x, 1.0f, 2.0f}, b3Quat_identity);
        b3Body_SetLinearVelocity(host.bodies[6], (b3Vec3){0.0f, 0.0f, 0.0f});
        b3Body_SetTransform(host.bodies[39], (b3Vec3){-x, 1.0f, -2.0f}, b3Quat_identity);
        b3Body_SetLinearVelocity(host.bodies[39], (b3Vec3){0.0f, 0.0f, 0.0f});
        tick_all();
        /* Every tick moves 5 cm; the copy trails by its playback delay and no more. */
        if (i > DELAY + 2) {
            const float lag = 0.15f + 0.05f * (float)DELAY;
            TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[6], guest.bodies[6]) < lag, "a carried body lagged its rate");
            TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[39], guest.bodies[39]) < lag, "a character lagged its rate");
        }
    }
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    body_sync_set_flags(guest.sync, ID0, 11);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
    for (int i = 0; i < 2 * DELAY + 4; i++) { /* the host plays them back, then the other guest */
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(11, body_sync_flags(other.sync, ID0), "the host's relay dropped the guest's flags");
}

/* A take-over moves physics to the newest state received and leaves the drawn pose where the
   copy showed it: the render offset holds the difference, and physics never sees it. It happens
   at the claim, so the caller's own moves from then on are never undone. */
static void test_a_take_over_keeps_the_drawn_pose(void) {
    tick_all();
    tick_all();
    for (int i = 0; i < 6; i++) {
        b3Body_SetLinearVelocity(host.bodies[2], (b3Vec3){6.0f, 0.0f, 0.0f});
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(2, 1);
    b3Vec3 drawn = b3Body_GetPosition(guest.bodies[2]), newest = b3Body_GetPosition(host.bodies[2]);
    float offset[3], turn[4];
    TEST_ASSERT_TRUE(body_sync_render_offset(guest.sync, id, offset, turn));
    drawn.x += offset[0];
    drawn.y += offset[1];
    drawn.z += offset[2];
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, id, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    body_sync_apply(guest.sync, ++tick_no);
    b3Vec3 p = b3Body_GetPosition(guest.bodies[2]);
    TEST_ASSERT_TRUE(body_sync_render_offset(guest.sync, id, offset, turn));
    /* The host's copy records carry 1/512 m. */
    TEST_ASSERT_TRUE_MESSAGE(fabsf(p.x - newest.x) <= SYNC_COPY_POSITION_STEP && fabsf(p.y - newest.y) <= SYNC_COPY_POSITION_STEP,
                             "physics did not continue from the newest state");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(p.x + offset[0] - drawn.x) < 1e-4f && fabsf(p.y + offset[1] - drawn.y) < 1e-4f, "the drawn pose jumped");
    TEST_ASSERT_TRUE(fabsf(offset[0]) > 0.05f); /* the copy played a tick behind the newest */
}

/* A claim takes over from the pose the claimant shows, as a take does: a moving copy is not put
   ahead to the newest state, and its render offset is not grown. */
static void test_a_claim_goes_on_from_the_pose_the_claimant_shows(void) {
    tick_all();
    tick_all();
    for (int i = 0; i < 6; i++) {
        b3Body_SetLinearVelocity(host.bodies[2], (b3Vec3){6.0f, 0.0f, 0.0f});
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(2, 1);
    b3Vec3 shown = b3Body_GetPosition(guest.bodies[2]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(host.bodies[2]).x - shown.x) > 0.05f, "the copy played its owner's present");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[2], shown) < 1e-4f, "the claim moved the body");
}

/* The offset a guest's claim leaves on a copy that glides out of a placement (its owner teleported
   3 m, past what max_speed reaches in a step), and how far the claim moved what is drawn. `plant`
   1 keeps the offset at the take, 2 bakes unchecked; `onto_her` stands her own body on the drawn
   pose before the claim; `ground` lays a static triangle mesh on the guest's floor (1) and gives
   the box a second shape on both sides, a compound of two (2), or a long thin plank flush with its
   bottom (4). */
static b3MeshData *ground_mesh;

static void claim_a_gliding_copy(bool onto_her, int ground, float *offset_left, float *drawn_moved) {
    tearDown();
    setUp();
    if (ground & 1) {
        if (!ground_mesh) {
            ground_mesh = b3CreateGridMesh(20, 20, 1.0f, 0, false);
        }
        b3BodyDef d = b3DefaultBodyDef();
        b3BodyId level = b3CreateBody(guest.world, &d);
        b3ShapeDef def = b3DefaultShapeDef();
        b3CreateMeshShape(level, &def, ground_mesh, (b3Vec3){1.0f, 1.0f, 1.0f});
    }
    if (ground & 6) {
        side_t *sides[] = {&host, &guest};
        for (int k = 0; k < 2; k++) {
            b3ShapeDef def = b3DefaultShapeDef();
            b3BoxHull knob = b3MakeOffsetBoxHull(0.1f, 0.1f, 0.1f, (b3Vec3){0.0f, 0.3f, 0.0f});
            b3BoxHull plank = b3MakeOffsetBoxHull(1.0f, 0.02f, 0.1f, (b3Vec3){0.0f, -0.18f, 0.0f});
            b3CreateHullShape(sides[k]->bodies[2], &def, (ground & 4) ? &plank.base : &knob.base);
        }
    }
    if (onto_her) {
        grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    }
    /* Asleep first, so the copy holds a rest pose and meets the move as one jump, not as a line
       between two sparse snapshots. */
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(2, 1);
    b3Vec3 at = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[2], (b3Vec3){at.x + 3.0f, at.y, at.z}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[2], true);
    float o[3] = {0}, turn[4];
    for (int i = 0; i < 10 + DELAY && sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) < 1.0f; i++) {
        tick_all();
        body_sync_render_offset(guest.sync, id, o, turn);
    }
    TEST_ASSERT_TRUE_MESSAGE(sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) >= 1.0f, "the copy was not placed");
    b3Vec3 p = b3Body_GetPosition(guest.bodies[2]);
    const float drawn[3] = {p.x + o[0], p.y + o[1], p.z + o[2]};
    if (onto_her) {
        b3Body_SetTransform(guest.bodies[0], (b3Vec3){drawn[0], drawn[1], drawn[2]}, b3Quat_identity);
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_render_offset(guest.sync, id, o, turn);
    p = b3Body_GetPosition(guest.bodies[2]);
    *offset_left = sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
    const float d[3] = {p.x + o[0] - drawn[0], p.y + o[1] - drawn[1], p.z + o[2] - drawn[2]};
    *drawn_moved = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

/* A guest's claim takes a gliding copy over from its drawn pose: the offset goes into the body, so
   nothing drawn moves and no glide goes on in her own hand. */
static void test_a_claim_bakes_the_drawn_offset(void) {
    float left, moved;
    claim_a_gliding_copy(false, 0, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "the claim left the copy's glide in the offset");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
}

/* The bake's check meets a level of any shape: on a triangle mesh floor (which the manifold
   cannot measure: Box3D's own overlap of the shrunk box answers) a claim still bakes, and so does
   a box of two shapes resting on it. */
static void test_a_claim_bakes_on_a_mesh_ground(void) {
    float left, moved;
    claim_a_gliding_copy(false, 1, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "a claim on a mesh floor did not bake");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    claim_a_gliding_copy(false, 3, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "a claim of a compound box on a mesh floor did not bake");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    claim_a_gliding_copy(false, 5, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "a claim of a box with a long thin plank on a mesh floor did not bake");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    tearDown();
    b3DestroyMesh(ground_mesh);
    ground_mesh = NULL;
    setUp();
}

/* A bake is a placement: where the drawn pose lies inside a body this side simulates (her own body
   stands there), the claim keeps the copy's pose and its offset, which glides out by the law. */
static void test_a_bake_never_lands_inside_this_sides_body(void) {
    float left, moved;
    claim_a_gliding_copy(true, 0, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left >= 0.5f, "the claim baked the copy into this side's body");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
}

/* What the caller does with a body it just claimed stays done: a grab carries it to the hand and
   makes it kinematic before the next apply, which must neither put it back at the newest state
   nor leave that jump in the render offset (the drawn body would overshoot the hand). */
static void test_a_claimed_body_keeps_what_the_caller_did_to_it(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(2, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    const b3Vec3 hand = {2.0f, 1.0f, 1.5f};
    b3Body_SetType(guest.bodies[2], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id, body_sync_id_make(39, 1)));
    b3Body_SetTransform(guest.bodies[2], hand, b3Quat_identity);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &guest);
    body_sync_apply(guest.sync, ++tick_no);
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[2]), "the apply undid the caller's motion type");
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[2], hand) < 1e-4f, "the apply put the body back");
    float offset[3], turn[4];
    bool has = body_sync_render_offset(guest.sync, id, offset, turn);
    TEST_ASSERT_TRUE_MESSAGE(!has || sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) < 1e-3f, "the drawn body overshoots the hand");
}

/* A copy is never driven past max_speed: a move it could not make in one step is a placement,
   and the render offset takes it. */
static void test_a_copy_is_never_driven_past_max_speed(void) {
    for (int i = 0; i < 90; i++) {
        tick_all(); /* asleep: the copy meets the move as one jump from a rest pose */
    }
    b3Vec3 at = b3Body_GetPosition(host.bodies[3]);
    b3Body_SetTransform(host.bodies[3], (b3Vec3){at.x + 1.8f, at.y, at.z}, b3Quat_identity); /* 1.8 m > 100 m/s / 60 */
    float most = 0.0f;
    for (int i = 0; i < 4 + DELAY; i++) {
        tick_all();
        b3Vec3 v = b3Body_GetLinearVelocity(guest.bodies[3]);
        TEST_ASSERT_TRUE_MESSAGE(sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) <= 100.0f + 1e-3f, "a copy was driven past max_speed");
        float offset[3], turn[4];
        body_sync_render_offset(guest.sync, body_sync_id_make(3, 1), offset, turn);
        most = fabsf(offset[0]) > most ? fabsf(offset[0]) : most;
    }
    TEST_ASSERT_TRUE_MESSAGE(most > 1.0f, "the placement's jump did not go to the render offset");
    TEST_ASSERT_TRUE(apart(host.bodies[3], guest.bodies[3]) < 0.05f);
}

/* The host's copy of a guest's body is driven by the guest's word plus a correction: the motion
   it reaches Box3D with stays within max_speed and max_spin when the owner sends the most the
   wire allows and the copy is off its pose. */
static void test_a_copys_motion_stays_within_the_caps(void) {
    max_spin = 20.0f; /* a spin Box3D turns in its steps unclipped */
    tearDown();
    setUp();
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(3, 1);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetTransform(guest.bodies[3], (b3Vec3){-30.0f, 3.0f, 0.0f}, b3Quat_identity);
    b3Body_SetGravityScale(guest.bodies[3], 0.0f);
    drives[drive_count++] = (drive_t){&guest, 3, {99.9f, 0.0f, 0.0f}};
    float fastest = 0.0f, spun = 0.0f;
    for (int i = 0; i < 24; i++) {
        b3Body_SetAngularVelocity(guest.bodies[3], (b3Vec3){0.0f, 19.99f, 0.0f});
        tick_no++;
        step(&guest);
        state(&guest, &host);
        records(&guest, &host);
        /* the copy a step behind its pose and turned off it */
        b3Vec3 at = b3Body_GetPosition(host.bodies[3]);
        b3Body_SetTransform(host.bodies[3], (b3Vec3){at.x - 0.1f, at.y, at.z}, b3MakeQuatFromAxisAngle((b3Vec3){0.0f, 1.0f, 0.0f}, 0.05f * (float)i));
        body_sync_apply(host.sync, tick_no);
        b3Vec3 v = b3Body_GetLinearVelocity(host.bodies[3]), w = b3Body_GetAngularVelocity(host.bodies[3]);
        float speed = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z), spin = sqrtf(w.x * w.x + w.y * w.y + w.z * w.z);
        TEST_ASSERT_TRUE_MESSAGE(speed <= 100.0f * (1.0f + 1e-5f), "a copy went into Box3D past max_speed");
        TEST_ASSERT_TRUE_MESSAGE(spin <= 20.0f * (1.0f + 1e-5f), "a copy went into Box3D past max_spin");
        fastest = speed > fastest ? speed : fastest;
        spun = spin > spun ? spin : spun;
        b3World_Step(host.world, 1.0f / 60.0f, 4);
        body_sync_collect(host.sync, tick_no);
    }
    TEST_ASSERT_TRUE(fastest > 95.0f && spun > 19.0f); /* the drive ran at the caps */
    max_spin = 200.0f;
    tearDown();
    setUp();
}

/* A guest hears every timeline through the host: when it joins the host again, the relayed
   timelines start over in its playback as in its receiver. */
static void test_a_guest_rejoining_forgets_the_relayed_timelines(void) {
    tick_all();
    grant(&other, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 20; i++) {
        b3Body_SetLinearVelocity(other.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    double played = 0.0;
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, ID0, &played));
    body_sync_seat_left(guest.sync, BODY_SYNC_SEAT_HOST);
    body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a relayed timeline outlived the guest's new join");
}

/* The host sends a guest's body to the other guest as its world plays it back, stamped with
   the guest's ownership, on its own clock: the other guest keeps exactly one timeline, the
   host's, and shows the body a playback delay behind the host's now. */
static void test_a_guest_keeps_one_timeline(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 40; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    body_sync_authority_t owner;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &owner));
    TEST_ASSERT_EQUAL_UINT8(GUEST, owner.seat);
    const sync_playback_t *pb = body_sync_core_playback(other.sync);
    uint32_t timelines = 0;
    for (uint8_t seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        timelines += pb->timelines[seat].active ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, timelines, "a guest keeps a timeline besides the host's");
    TEST_ASSERT_TRUE(pb->timelines[BODY_SYNC_SEAT_HOST].active);
    double played = 0.0, guest_seat = 0.0, host_seat = 0.0;
    TEST_ASSERT_TRUE(body_sync_playback(other.sync, ID0, &played));
    TEST_ASSERT_TRUE(played <= (double)tick_no && played >= (double)tick_no - 30.0);
    TEST_ASSERT_TRUE(body_sync_seat_playback(other.sync, GUEST, &guest_seat) && body_sync_seat_playback(other.sync, BODY_SYNC_SEAT_HOST, &host_seat));
    TEST_ASSERT_TRUE(guest_seat == host_seat);
    const sync_limits_t limits = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &limits));
    bool seen = false;
    for (int n = 0; n < 8 && !seen; n++) {
        tick_no++;
        step(&host);
        uint32_t size = 0;
        while (body_sync_write_state(host.sync, OTHER, packet, 1200, &size)) {
            uint32_t count = 0;
            char why[96];
            TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, packet, size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
            for (uint32_t k = 0; k < count; k++) {
                if (got[k].slot == 0) {
                    TEST_ASSERT_TRUE_MESSAGE(got[k].owner == GUEST && got[k].epoch == owner.number, "a copy went out under another ownership");
                    seen = true;
                }
            }
            uint32_t number = host.numbers[OTHER]++;
            body_sync_state_sent(host.sync, OTHER, number);
            body_sync_resolve(host.sync, OTHER, number, true);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(seen, "the host did not send the guest's moving body");
}

/* On the host a guest's dynamic body is held dynamic, so it pushes and is held as the guest's
   own would be; elsewhere copies stay kinematic. */
static void test_a_guests_body_is_dynamic_on_the_host(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[0]), "the host held a guest's body kinematic");
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(other.bodies[0]));
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(guest.bodies[1]));
}

/* A body already local keeps the velocity it simulated when a record moves its motion: a
   throw made while a claim is optimistic survives the host's grant, which carries motion. */
static void test_a_local_body_keeps_its_velocity_on_a_motion_take(void) {
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_no++;
    step(&guest); /* local at once: the copy is taken over */
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){8.0f, 0.0f, 0.0f});
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &guest);
    tick_no++;
    step(&guest);
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetLinearVelocity(guest.bodies[0]).x > 7.0f, "a motion take reset a local body's own velocity");
}

/* The host's states of a body a guest claimed optimistically, sent before the host refused,
   are what the guest's copy plays once the refusal arrives: not the snapshots from before the
   claim. */
static void test_a_copy_again_plays_what_came_while_it_was_local(void) {
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    b3Body_SetTransform(host.bodies[0], (b3Vec3){6.0f, 0.2f, 6.0f}, b3Quat_identity);
    for (int i = 0; i < 4 + DELAY; i++) { /* the host moves it and says so; the guest is still local */
        tick_no++;
        step(&host);
        step(&guest);
        state(&host, &guest);
    }
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    for (int i = 0; i < 4 + DELAY; i++) { /* nothing more from the host: the buffer is all it has */
        tick_no++;
        step(&guest);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) < 0.05f, "a copy again did not play the host's state");
}

/* A body a guest took and moved, a copy again before the host says anything newer, stays where
   the guest left it: it never goes back to the snapshots from before its take, and reports no
   playback, before the apply that drives it as a copy nor after it: those snapshots are no
   picture of what it shows. */
static void test_a_copy_again_does_not_replay_old_snapshots(void) {
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){5.0f, 0.2f, 5.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    tick_no++;
    step(&guest);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    double played;
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a copy not yet driven reported a playback");
    tick_no++;
    step(&guest);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(at.x - 5.0f) < 0.05f && fabsf(at.z - 5.0f) < 0.05f, "a copy went back to snapshots from before its take");
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a copy with only snapshots from before its take reported a playback");
}

/* A body that was local from its bind and becomes a copy for the first time keeps its drawn
   pose: the first placement goes to the render offset. */
static void test_a_body_bound_local_keeps_its_drawn_pose_as_a_copy(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(9, 1);
    b3Vec3 at = b3Body_GetPosition(host.bodies[9]);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    /* The guest moves it before its first state goes out: the host's first snapshot of it is
       0.5 m from where the host draws it, and the copy's first placement is there. */
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){at.x + 0.5f, at.y, at.z}, b3Quat_identity);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    float last = at.x;
    for (int i = 0; i < 5; i++) { /* that snapshot plays a tick or two later; the offset gives it back */
        tick_all();
        float offset[3], turn[4];
        body_sync_render_offset(host.sync, id, offset, turn);
        float drawn = b3Body_GetPosition(host.bodies[9]).x + offset[0];
        TEST_ASSERT_TRUE_MESSAGE(fabsf(drawn - last) < 0.1f, "a body bound local jumped on its first copy entry");
        last = drawn;
    }
    for (int i = 0; i < 20; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[9], guest.bodies[9]) < 0.05f, "the copy never reached the guest's pose");
}

/* A forced move that overtakes a claim still waiting leaves the owner's snapshots good: the
   copy plays them, not the claimant's pose. */
static void test_a_forced_move_while_the_claim_waits_keeps_the_owners_snapshots(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(10, 1);
    b3Vec3 at = b3Body_GetPosition(host.bodies[10]);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_no++;
    step(&guest);
    b3Body_SetTransform(guest.bodies[10], (b3Vec3){at.x + 0.6f, at.y, at.z}, b3Quat_identity);
    tick_no++;
    step(&guest);
    records(&guest, &host); /* the claim waits on the host, unanswered */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, id, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    for (int i = 0; i < 3; i++) { /* nothing more from the host */
        tick_no++;
        step(&guest);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, id));
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[10]).x - at.x) < 0.05f, "the owner's snapshots were dropped");
}

static const sync_limits_t LIMITS = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};

/* A host packet by hand: one copy record of `slot` at x, owned by `owner` under ownership
   `forge_number` (the bodies are bound under the host's 0), with `forge_flags`. */
static uint8_t forge_generation = 1;
static uint16_t forge_number;

static uint32_t forge(uint16_t slot, float x, uint8_t owner) {
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = slot;
    r.generation_low = forge_generation;
    r.position[0] = x;
    r.position[1] = 0.2f;
    r.rotation[3] = 1.0f;
    r.owner = owner;
    r.epoch = forge_number;
    r.rare.hold = (uint8_t)BODY_SYNC_HOLD_UNTIL_RELEASE;
    r.rare.holder_slot = BODY_SYNC_BODIES_MAX;
    r.rare.flags = forge_flags;
    TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
    sync_packet_writer_t w;
    sync_packet_begin(&w, packet, sizeof(packet));
    TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
    return sync_packet_finish(&w);
}

/* A burst that overfills the copy's buffer before playback reaches it is thinned; the one
   record that carried a data change may be among those dropped, yet the data plays: the seam
   files every record with the data received so far. */
static void test_thinning_keeps_a_data_change(void) {
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    const body_sync_id_t id = body_sync_id_make(5, 1);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[5]);
    const uint32_t base = tick_no + 2u;
    for (uint32_t k = 1; k <= 3u * SYNC_PLAYBACK_SNAPSHOTS; k++) {
        sync_record_t r;
        memset(&r, 0, sizeof(r));
        r.slot = 5;
        r.generation_low = 1;
        r.sim = true;
        r.position[0] = at.x + 0.01f * (float)k;
        r.position[1] = at.y;
        r.position[2] = at.z;
        r.rotation[3] = 1.0f;
        r.velocity[0] = 0.6f;
        r.rare.holder_slot = BODY_SYNC_BODIES_MAX;
        r.rare.has_data = k == 3u;
        r.rare.data_size = 2;
        r.rare.data[0] = r.rare.data[1] = 7;
        TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
        sync_packet_writer_t w;
        sync_packet_begin(&w, packet, sizeof(packet));
        TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
        uint32_t size = sync_packet_finish(&w);
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, base + k, packet, size));
    }
    uint8_t got[BODY_SYNC_DATA_MAX] = {0};
    for (int i = 0; i < 3 * SYNC_PLAYBACK_SNAPSHOTS + DELAY + 4; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, body_sync_data(guest.sync, id, got, sizeof(got)), "thinning dropped the data change");
    TEST_ASSERT_EQUAL_UINT8(7, got[0]);
}

/* What a copy shows of its flags never steps back, on a guest and through the host's relay,
   from the session's start and across a handover: one source, the block played at its time. */
static void test_a_copys_flags_never_step_back(void) {
    uint8_t seen_guest = 0, seen_other = 0, seen_host = 0, flags = 0;
    for (int i = 0; i < 160; i++) {
        if (i < 40 && i % 4 == 0) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, ID0, ++flags));
        }
        if (i == 50) {
            grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
        }
        if (i >= 60 && i < 80 && i % 4 == 0) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(guest.sync, ID0, ++flags));
        }
        tick_all();
        uint8_t g = body_sync_flags(guest.sync, ID0), o = body_sync_flags(other.sync, ID0), h = body_sync_flags(host.sync, ID0);
        TEST_ASSERT_TRUE_MESSAGE(g >= seen_guest && o >= seen_other, "a copy's flags stepped back");
        TEST_ASSERT_TRUE_MESSAGE(i <= 50 || h >= seen_host, "the host's copy's flags stepped back");
        seen_guest = g;
        seen_other = o;
        seen_host = i > 50 ? h : 0;
    }
    TEST_ASSERT_EQUAL_UINT8(flags, body_sync_flags(other.sync, ID0));
    TEST_ASSERT_EQUAL_UINT8(flags, body_sync_flags(host.sync, ID0));
}

/* A record of a newer ownership is taken whatever its tick: a new owner's ticks are not ordered
   against the old one's. A late one of the old ownership after it is not taken. */
static void test_a_newer_ownership_is_taken_whatever_its_tick(void) {
    tick_all();
    const body_sync_id_t id = body_sync_id_make(5, 1);
    body_sync_traffic_t t0, t1;
    uint32_t size = forge(5, 1.0f, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 2u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, id, &seen));
    forge_number = (uint16_t)(seen.number + 1u);
    size = forge(5, 1.2f, OTHER);
    forge_number = 0;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 1u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale, t1.stale, "a newer ownership was ordered by the old one's tick");
    TEST_ASSERT_EQUAL_UINT32(t0.rejected, t1.rejected);
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, id, &seen));
    TEST_ASSERT_EQUAL_UINT8(OTHER, seen.seat);
    size = forge(5, 1.1f, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 3u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t1.stale + 1u, t0.stale, "a late state of the old ownership was taken");
}

/* A body gone from one guest to the host and on to the other guest: until the new owner's first
   state comes, the host sends nothing of it, never the old owner's pose stamped as the new one's. */
static void test_the_host_relays_no_old_owners_state_under_a_new_owner(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    const b3Vec3 old = b3Body_GetPosition(guest.bodies[0]);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    tick_all();
    b3Body_SetTransform(host.bodies[0], (b3Vec3){old.x + 5.0f, old.y, old.z}, b3Quat_identity);
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    for (int n = 0; n < 4; n++) {
        tick_no++;
        step(&host);
        uint32_t size = 0;
        while (body_sync_write_state(host.sync, GUEST, packet, 1200, &size)) {
            uint32_t count = 0;
            char why[96];
            TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, packet, size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
            for (uint32_t k = 0; k < count; k++) {
                TEST_ASSERT_FALSE_MESSAGE(got[k].slot == 0 && got[k].owner == OTHER && fabsf(got[k].position[0] - old.x) < 1.0f,
                                          "the host sent the old owner's pose under the new owner");
            }
            uint32_t number = host.numbers[GUEST]++;
            body_sync_state_sent(host.sync, GUEST, number);
            body_sync_resolve(host.sync, GUEST, number, true);
        }
    }
}

/* The host's state to the guest this tick, written and acked but held back: late in flight. */
static uint8_t held_packet[1500];
static uint32_t held_size, held_tick;

static bool carries(const uint8_t *data, uint32_t size, uint16_t slot) {
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, data, size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    for (uint32_t k = 0; k < count; k++) {
        if (got[k].slot == slot) {
            return true;
        }
    }
    return false;
}

/* Ticks every side until the host's packet to the guest carries `slot`, and holds that one back. */
static void tick_until_held(uint16_t slot) {
    for (int i = 0; i < 60; i++) {
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        state(&other, &host);
        state(&guest, &host);
        uint32_t size = 0;
        TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, held_packet, 1200, &size));
        uint32_t n = host.numbers[GUEST]++;
        body_sync_state_sent(host.sync, GUEST, n);
        body_sync_resolve(host.sync, GUEST, n, true);
        if (carries(held_packet, size, slot)) {
            held_size = size;
            held_tick = tick_no;
            return;
        }
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, held_packet, size));
        state(&host, &other);
    }
    TEST_FAIL_MESSAGE("the host never sent the body");
}

static void hold_back_host_state(uint16_t slot) {
    held_size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, held_packet, 1200, &held_size));
    held_tick = tick_no;
    uint32_t n = host.numbers[GUEST]++;
    body_sync_state_sent(host.sync, GUEST, n);
    body_sync_resolve(host.sync, GUEST, n, true);
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, held_packet, held_size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    bool has = false;
    for (uint32_t k = 0; k < count; k++) {
        has = has || got[k].slot == slot;
    }
    TEST_ASSERT_TRUE_MESSAGE(has, "the held-back packet does not carry the body");
}

/* The other guest wins box 5 and carries it; `claim_first`: the guest's own claim of it waits
   unheard meanwhile and is refused after. `rejoin_first`: the guest joined the host again just
   before, so it holds no state of the box. `late_host`: a host state of the box from before the
   move arrives after the new owner's. The guest ends with the new owner's holder and motion,
   which the host's relays carried once and do not repeat. */
static void carried_by_the_other(bool claim_first, bool rejoin_first, bool late_host) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1), carrier = body_sync_id_make(39, 1);
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    if (late_host) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        hold_back_host_state(5);
        state(&host, &other);
        state(&guest, &host);
        state(&other, &host);
    }
    if (rejoin_first) {
        body_sync_seat_left(guest.sync, BODY_SYNC_SEAT_HOST);
        body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    }
    if (claim_first) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    }
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetType(other.bodies[5], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(other.sync, box, carrier));
    for (int i = 0; i < 10; i++) { /* the guest's claim, if any, stays unheard */
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        state(&other, &host);
        state(&host, &other);
        state(&host, &guest);
        records(&other, &host);
        records(&host, &other);
        if (!claim_first) {
            state(&guest, &host);
            records(&host, &guest);
        }
    }
    if (late_host) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, held_tick, held_packet, held_size));
    }
    if (claim_first) {
        records(&guest, &host);
        body_sync_claim_event_t c;
        while (body_sync_poll_claim(host.sync, &c)) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
        }
        records(&host, &guest);
    }
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_EQUAL_UINT8(OTHER, seen.seat);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(carrier, seen.holder, "the guest lost the new owner's holder");
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[5]), "the guest's copy lost the new owner's motion");
}

static void test_a_claim_waiting_takes_the_new_owners_groups_from_its_first_relay(void) { carried_by_the_other(true, false, false); }

/* A late state of the old owner is of an older ownership: it replaces nothing of the new one's. */
static void test_a_late_state_of_the_old_owner_keeps_the_new_owners_groups(void) { carried_by_the_other(false, false, true); }
static void test_a_late_state_of_the_old_owner_keeps_the_groups_a_claim_waiting_took(void) { carried_by_the_other(true, false, true); }

/* With no state of the body held, a claim waiting still keeps the groups of the first relay. */
static void test_a_claim_waiting_with_no_state_held_keeps_the_relays_groups(void) { carried_by_the_other(true, true, false); }

/* One tick of every side, the guest's reliable records to the host and the host's to the guest
   delivered only when asked: a claim unheard, an announcement late. */
static void tick_some(bool guest_records, bool host_records) {
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    if (host_records) {
        records(&host, &guest);
    }
    records(&host, &other);
    if (guest_records) {
        records(&guest, &host);
    }
    records(&other, &host);
}

/* The other guest owns box 5 and drives it along x at 2 m/s. */
static void the_other_drives_the_box(void) {
    tick_all();
    grant(&other, body_sync_id_make(5, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
}

/* The guest's copy of box 5 goes on with the other guest's, under its ownership. */
static void the_guest_follows_the_others_box(void) {
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, body_sync_id_make(5, 1), &seen));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(OTHER, seen.seat, "the guest lost the box's owner");
    /* The guest plays the host's copy: two playback delays behind the owner, at 2 m/s. */
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[5], guest.bodies[5]) < 0.15f + 2.0f * (float)(2 * DELAY) / 60.0f, "the guest's copy froze");
}

/* A claim of the other guest's box, cancelled before the host answers, leaves the owner's stream
   to the copy: the cancel moves no owner. */
static void test_a_cancelled_claim_keeps_the_owners_stream(void) {
    the_other_drives_the_box();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_some(false, true);
    tick_some(false, true);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, box));
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    the_guest_follows_the_others_box();
}

/* The same claim timed out unanswered. */
static void test_a_timed_out_claim_keeps_the_owners_stream(void) {
    the_other_drives_the_box();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    for (uint32_t i = 0; i < (uint32_t)(SYNC_POLICY_CLAIM_ANSWER_MAX_S * 60.0f) + 20u; i++) {
        tick_some(false, true);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    the_guest_follows_the_others_box();
}

/* The box moves to the other guest while the guest's clock of the host jumps: the relays after
   the jump carry the new ownership, acked, and the announcement is late. They bring it. */
static void test_samples_across_a_clock_jump_bring_the_owner(void) {
    tick_all();
    grant(&other, body_sync_id_make(6, 1), BODY_SYNC_HOLD_UNTIL_RELEASE); /* the other's timeline runs */
    drives[drive_count++] = (drive_t){&other, 6, {1.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    guest_tick_offset = 200;
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(other.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&other, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &other);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 30; i++) {
        tick_some(true, false);
    }
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(OTHER, seen.seat, "the ownership in the samples after the jump was lost");
    /* The guest plays the host's copy: two playback delays behind the owner, at 2 m/s. */
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[5], guest.bodies[5]) < 0.15f + 2.0f * (float)(2 * DELAY) / 60.0f, "the guest's copy froze");
}

/* States of the box that reach the guest before it binds the box are dropped, acked; bound
   under the scene's authority after, it takes the owner from the stamps that follow. */
static void test_a_body_bound_after_its_states_takes_the_owner_from_the_stamps(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, box));
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 5; i++) {
        tick_all();
    }
    body_sync_bind_t bind = {.body = guest.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, box, &bind));
    the_guest_follows_the_others_box();
}

/* HOST -> other guest -> HOST: a host state of the first ownership, late, is refused after the
   host took the box back, though on the same timeline as the host's newest. */
static void test_a_late_state_of_an_earlier_host_ownership_is_refused(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    hold_back_host_state(5);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, box, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, held_packet, held_size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    body_sync_traffic_t t0, t1;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, held_tick, held_packet, held_size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale + count, t1.stale, "a late record of an earlier ownership was taken");
}

/* Delivers the held-back host packet's record of `slot`, alone, to the guest: it must be refused. */
static void the_held_record_is_refused(uint16_t slot) {
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    static uint8_t one[256];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, held_packet, held_size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    sync_packet_writer_t w;
    sync_packet_begin(&w, one, sizeof(one));
    for (uint32_t k = 0; k < count; k++) {
        if (got[k].slot == slot) {
            TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &got[k]));
        }
    }
    uint32_t size = sync_packet_finish(&w);
    body_sync_traffic_t t0, t1;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, held_tick, one, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale + 1u, t1.stale, "a late record of an earlier ownership was taken");
}

/* The guest has followed the other guest's box; the host's announcement of its own take reaches
   it before any host state of the box. A relay of the other's, its newest sample, late, is of
   the ownership before: refused. */
static void test_an_announced_ownership_orders_before_its_first_state(void) {
    the_other_drives_the_box();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    tick_until_held(5);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, box, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seen.seat, "the announcement did not reach the guest");
    the_held_record_is_refused(5);
}

/* HOST -> other guest -> HOST, and the guest hears no state between: the announcement alone moves
   its ownership past the host's first, whose late state is refused. */
static void test_an_announcement_alone_moves_past_the_first_ownership(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    drives[drive_count++] = (drive_t){&host, 5, {1.0f, 0.0f, 0.0f}};
    tick_until_held(5);
    drive_count--;
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, box, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_TRUE_MESSAGE(seen.number != 0, "the announcement did not reach the guest");
    the_held_record_is_refused(5);
}

/* HOST -> the guest -> HOST, the guest's own take and release: a host state from before its take,
   late past the whole ownership, is of the first ownership and refused. */
static void test_a_state_from_before_the_guests_own_take_is_refused_after_it(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    drives[drive_count++] = (drive_t){&host, 5, {1.0f, 0.0f, 0.0f}};
    tick_until_held(5);
    drive_count--;
    grant(&guest, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, box));
    for (int i = 0; i < 5; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, box));
    records(&guest, &host);
    records(&host, &guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    the_held_record_is_refused(5);
}

/* The host's flags of a box change in the first packet after the guest's clock of the host
   jumps: its groups are known at the host and never sent again. The copy plays them. */
static void test_groups_play_across_a_clock_jump(void) {
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 3));
    drives[drive_count++] = (drive_t){&host, 5, {1.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 20; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(guest.sync, box));
    guest_tick_offset = 200;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 5));
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(5, body_sync_flags(guest.sync, box), "the copy plays the flags from before the jump");
}

/* While the guest's claim of the host's box waits, a host state with new flags arrives, then an
   older one late. Refused, the copy plays them: the new flags show only once its playback
   reaches their sample, not with the older sample's pose. */
static void test_a_late_older_sample_shows_no_newer_groups_before_their_tick(void) {
    for (int i = 0; i < 20; i++) {
        tick_all();
    }
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL_UINT8(0, body_sync_flags(guest.sync, box));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    const b3Vec3 at = b3Body_GetPosition(host.bodies[5]);
    forge_flags = 5;
    uint32_t size = forge(5, at.x + 3.0f, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 3, packet, size));
    forge_flags = 3;
    size = forge(5, at.x, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 1, packet, size));
    forge_flags = 0;
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    bool shown = false;
    for (int i = 0; i < 30 && !shown; i++) {
        tick_no++;
        step(&guest);
        shown = body_sync_flags(guest.sync, box) == 5;
        if (shown) {
            TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[5]).x > at.x + 2.5f, "the new flags showed with the older sample's pose");
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(shown, "the new flags never showed");
}

/* A sleeping box's flags change while the guest's clock of the host jumps: one acknowledged
   packet carries them, and the box sends no pose after. The copy plays the new flags. */
static void test_groups_of_a_sleeping_body_play_across_a_clock_jump(void) {
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 3));
    for (int i = 0; i < 240; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(b3Body_IsAwake(host.bodies[5]));
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(guest.sync, box));
    guest_tick_offset = 200;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 5));
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(b3Body_IsAwake(host.bodies[5]));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(5, body_sync_flags(guest.sync, box), "the sleeping copy kept the flags from before the jump");
}

/* Records the seam does not take (here for a body of another generation) do not feed the clock. */
static void test_only_taken_records_move_a_timeline(void) {
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    const body_sync_id_t watched = body_sync_id_make(6, 1);
    double after = 0.0;
    tick_all();
    const uint32_t real_newest = tick_no;
    forge_generation = 2; /* stale: dropped and counted, never taken */
    for (int i = 0; i < 20; i++) {
        tick_no++;
        body_sync_apply(guest.sync, tick_no);
        uint32_t size = forge(0, 1.0f, BODY_SYNC_SEAT_HOST);
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
    }
    forge_generation = 1;
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, watched, &after));
    TEST_ASSERT_TRUE_MESSAGE(after <= (double)real_newest, "records the seam dropped moved its clock");
}

/* A claimant refused is a copy again: its drawn pose goes on from where it was, the render
   offset taking the move back to the owner's pose. */
static void test_a_copy_again_keeps_its_drawn_pose(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(4, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_no++;
    step(&guest);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[4]);
    b3Body_SetTransform(guest.bodies[4], (b3Vec3){at.x + 0.4f, at.y, at.z}, b3Quat_identity);
    tick_no++;
    step(&guest);
    float offset[3], turn[4];
    b3Vec3 p = b3Body_GetPosition(guest.bodies[4]);
    body_sync_render_offset(guest.sync, id, offset, turn);
    float drawn_before = p.x + offset[0];
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    tick_all();
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, id));
    p = b3Body_GetPosition(guest.bodies[4]);
    body_sync_render_offset(guest.sync, id, offset, turn);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(p.x + offset[0] - drawn_before) < 0.05f, "the drawn pose jumped back to the owner's");
    TEST_ASSERT_TRUE(fabsf(p.x - at.x) < 0.01f); /* physics is the owner's */
}

/* The handover records carry the data bytes, as they carry flags: a grant right after the host
   set them, and a release right after the guest did, need no state packet. */
static void test_the_data_rides_in_the_handover(void) {
    tick_all();
    const body_sync_id_t id = body_sync_id_make(7, 1);
    const uint8_t mine[3] = {4, 5, 6}, theirs[2] = {9, 1};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(host.sync, id, mine, 3));
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    uint8_t got[BODY_SYNC_DATA_MAX];
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(3, body_sync_data(guest.sync, id, got, sizeof(got)), "the grant lost the data");
    TEST_ASSERT_EQUAL_MEMORY(mine, got, 3);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(guest.sync, id, theirs, 2));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id));
    records(&guest, &host);
    tick_no++;
    body_sync_apply(host.sync, tick_no);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, body_sync_data(host.sync, id, got, sizeof(got)), "the release lost the data");
    TEST_ASSERT_EQUAL_MEMORY(theirs, got, 2);
}

/* Flags and data on a copy read as of its playback time, not as of the newest packet. */
static void test_a_copy_reads_its_groups_at_playback_time(void) {
    for (int i = 0; i < DELAY + 2; i++) {
        tick_all(); /* the copy plays its first groups */
    }
    const body_sync_id_t id = body_sync_id_make(8, 1);
    const uint8_t bytes[1] = {42};
    body_sync_set_flags(host.sync, id, 5);
    body_sync_set_data(host.sync, id, bytes, 1);
    tick_all(); /* received after the guest's apply: not yet played */
    uint8_t got[BODY_SYNC_DATA_MAX];
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, body_sync_flags(guest.sync, id), "flags read as of the newest packet");
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_data(guest.sync, id, got, sizeof(got)));
    for (int i = 0; i < DELAY + 1; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(5, body_sync_flags(guest.sync, id));
    TEST_ASSERT_EQUAL_UINT32(1, body_sync_data(guest.sync, id, got, sizeof(got)));
}

/* A dynamic hold follows its owner: kinematic when the owner made it so, its locks as the owner
   set them (a character cannot tip over on the host). */
static void test_a_dynamic_hold_follows_its_owners_motion(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetMotionLocks(guest.bodies[0], (b3MotionLocks){.angularX = true, .angularZ = true});
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    b3MotionLocks l = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(l.angularX && l.angularZ && !l.angularY && !l.linearX, "the dynamic hold dropped its owner's locks");
    b3Body_SetType(guest.bodies[0], b3_kinematicBody);
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(host.bodies[0]), "a kinematic owner's body was held dynamic");
}

/* Past the offset's reach a dynamic copy is placed, keeping its owner's velocity; a body that is
   a copy again with nothing played yet stops where it is. With max_speed this high the speed
   cap would let the correction drive it, so the 2 m rule is what places it. */
static void test_a_far_dynamic_copy_is_placed_moving(void) {
    tearDown();
    max_speed = 400.0f;
    setUp();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
        tick_all();
    }
    b3Vec3 at = b3Body_GetPosition(guest.bodies[0]);
    /* across, clear of the host's own bodies: a placement into one of them would wait */
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){at.x, at.y, at.z - 3.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
    bool placed = false;
    for (int i = 0; i < 6 + DELAY && !placed; i++) { /* a slow body's snapshots come every other tick */
        tick_all();
        placed = apart(host.bodies[0], guest.bodies[0]) < 0.15f;
    }
    max_speed = 100.0f;
    TEST_ASSERT_TRUE_MESSAGE(placed, "a dynamic copy 3 m off was corrected, not placed");
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetLinearVelocity(host.bodies[0]).x > 1.5f, "a placed dynamic copy was stopped");
}

/* A copy with nothing ever received (the host has no such body) is held still, whatever
   velocity it was left with. */
static void test_a_copy_with_nothing_known_stays(void) {
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.gravityScale = 0.0f;
    d.position = (b3Vec3){-5.0f, 3.0f, -5.0f};
    b3BodyId extra = b3CreateBody(guest.world, &d);
    b3ShapeDef sd = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(extra, &sd, &cube.base);
    body_sync_bind_t bind = {.body = extra, .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, body_sync_id_make(60, 1), &bind));
    b3Body_SetLinearVelocity(extra, (b3Vec3){3.0f, 0.0f, 0.0f});
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(extra).x + 5.0f) < 0.06f, "a copy with nothing to play coasted");
}

/* A state whose body names itself its holder is refused whole and counted; a holder this side has
   not bound is an ordering effect, read as none and counted stale. */
static void test_a_received_holder_is_checked(void) {
    for (int i = 0; i < 90; i++) {
        tick_all(); /* quiet: the host sends nothing more of the cubes */
    }
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    body_sync_traffic_t before, after;
    for (int round = 0; round < 2; round++) {
        sync_record_t r;
        memset(&r, 0, sizeof(r));
        r.slot = 3;
        r.generation_low = 1;
        r.position[0] = 3.0f;
        r.position[1] = 0.2f;
        r.rotation[3] = 1.0f;
        r.rare.holder_slot = 37; /* a slot bound under another generation */
        r.rare.holder_generation_low = 3;
        TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
        if (round == 0) { /* itself, past the writer's own check */
            r.rare.holder_slot = 3;
            r.rare.holder_generation_low = 1;
        }
        sync_packet_writer_t w;
        sync_packet_begin(&w, packet, sizeof(packet));
        TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
        uint32_t size = sync_packet_finish(&w);
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before));
        body_sync_result_t got = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size);
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after));
        if (round == 0) {
            TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_FORMAT, got, "a body holding itself was taken");
            TEST_ASSERT_EQUAL_UINT32(before.refused + 1u, after.refused);
        } else {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, got);
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.stale + 1u, after.stale, "a holder read as none went uncounted");
            body_sync_authority_t a;
            TEST_ASSERT_TRUE(body_sync_authority(guest.sync, body_sync_id_make(3, 1), &a));
            TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
        }
    }
    /* The refused holder was counted with the state that named it; a later state of the body that
       names no holder does not count it again. */
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = 3;
    r.generation_low = 1;
    r.position[0] = 3.1f;
    r.position[1] = 0.2f;
    r.rotation[3] = 1.0f;
    r.rare.holder_slot = BODY_SYNC_BODIES_MAX;
    TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
    sync_packet_writer_t w;
    sync_packet_begin(&w, packet, sizeof(packet));
    TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
    uint32_t size = sync_packet_finish(&w);
    TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 5u, packet, size));
    TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.stale, after.stale, "a refused holder was counted again by a state that did not name it");
}

/* A refused holder is counted once, with the state that first named it: an older state that
   reaches the copy after the claim ended is refused whole and counted as late, and a newer one
   naming the same holder counts nothing. */
static void test_a_reordered_older_state_does_not_count_a_refused_holder_again(void) {
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_traffic_t before, after;
    const uint32_t ahead[3] = {tick_no + 6u, tick_no + 3u, tick_no + 7u};
    for (int round = 0; round < 3; round++) {
        sync_record_t r;
        memset(&r, 0, sizeof(r));
        r.slot = 0;
        r.generation_low = 1;
        r.position[0] = 3.0f;
        r.position[1] = 0.2f;
        r.rotation[3] = 1.0f;
        r.rare.holder_slot = 37; /* a slot bound under another generation */
        r.rare.holder_generation_low = 3;
        TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
        sync_packet_writer_t w;
        sync_packet_begin(&w, packet, sizeof(packet));
        TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
        uint32_t size = sync_packet_finish(&w);
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, ahead[round], packet, size));
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after));
        if (round == 0) {
            TEST_ASSERT_TRUE_MESSAGE(after.stale > before.stale, "the refused holder of a claimed body went uncounted");
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
        } else {
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.stale + (round == 1 ? 1u : 0u), after.stale, "a state counted the holder again");
        }
    }
}

/* A copy whose owner's pose lies inside the guest's own body: how close it came to her body in
   the first `early` ticks, and the first tick it stood within 0.1 m of its owner's pose, where only
   a placement puts it while her body is there (-1 never). */
typedef struct inside_run {
    float early_nearest;
    int placed_at;
} inside_run_t;

/* ---- bodies driven by hand ---- */

static body_sync_id_t id_of(uint32_t i) { return body_sync_id_make(i, 1); }

/* A scene change made on every side alike, before anyone moves it. */
static void place_everywhere(uint32_t i, float x, float y, float z) {
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        b3Body_SetTransform(sides[k]->bodies[i], (b3Vec3){x, y, z}, b3Quat_identity);
        b3Body_SetAwake(sides[k]->bodies[i], true); /* the host sends the new pose */
    }
}


/* The guest's box goes back at rest while her own pose and the host's are apart by the copy
   grid and by how each world settled it (`host_off`: the host's copy set aside, as its world may
   have settled it). The host settles its copy exactly on her rest pose and says so; only then
   does she give it up, so at the return the two worlds hold one pose: her body moves by nothing
   when it turns into a copy, nor when the host's first states of it come, and the host goes on
   from her very pose. Returns the most her body moved from her release on. */
typedef struct return_run {
    float moved;     /* her body from its pose at the release, metres (and quaternion components) */
    float host_gap;  /* the host's body from hers at the release */
    float offset_m;  /* her copy's render offset, the most it reached */
    bool returned;
} return_run_t;

/* A move under a tenth of a millimetre no eye sees: float noise, and a held body's own settling
   within its step before it is set back; a correction shows as millimetres. */
#define RETURN_STILL_M 1e-4f


/* The host's word names a rest; she gives the body up only while that rest still holds at the
   release. Her box, asleep on its rest pose with the word on its way, is moved 1 mm (past
   REST_HOLD_DRIFT_M, within the 2 mm a quiet body may wander) and, with `back`, set back on its
   pose the next tick: the old rest ended, a new one begins on the same pose. She never releases
   with her body set back further than the drift bound, and the new rest gets its own word: the box
   goes back well before the age bound (600 ticks). Planted, the release checks only the rest of
   the last collect and sets her body back the whole millimetre. Returns the largest set-back at a
   release, and whether she released. The host's word for the first rest is held on its way and
   arrives just before the move. */
typedef struct drift_run {
    float set_back;
    bool returned;
    int returned_after;
} drift_run_t;

/* She returns box 2 at rest while box 3, still hers (its word dropped), lies on it. Box 2 stays
   dynamic while her box leans on it; planted to enter the rest hold at once, it is pinned and keeps
   the contacts box 3 rests on. Turned kinematic (planted), it dropped them and Box3D built them anew
   without their impulses, a jolt that set a leaning pile of hers sliding (the stand's rest breaks).
   Returns whether box 2 was held after the return, and box 3's fastest speed and largest move in a
   tick over the next 60 ticks. */
typedef struct lean_run {
    bool held;
    float leaner_speed;
    float leaner_step;
} lean_run_t;

/* Box 3, hers, stands tilted against box 2's side: a lean held by friction at both contacts. She
   releases box 2, which enters the rest hold under the lean. Pinned, it keeps the contact
   box 3 leans on; turned kinematic (planted), it dropped it, and the contact Box3D built anew had no
   impulse to hold the lean for a step: box 3 slid. A static slab backs box 2, so the lean cannot push
   it away. Returns box 3's tilt before the release, whether box 2 was held, and box 3's fastest speed
   and largest move in a tick over the next 60 ticks. */
/* A lean that kept its contacts does not move: under the solver's noise, far below a slide. */
#define LEAN_HELD_SPEED 1e-3f

typedef struct lean_pile {
    float tilt;
    lean_run_t run;
} lean_pile_t;

/* A throw leaves the hand inside its thrower's reach, and on another side her copy and its copy
   play from different states. Every side keeps them apart until the throw has travelled her
   half-width, its own half-diagonal and the speculative distance at its release speed, and no
   longer: a later touch is a real one. */
static void test_a_throw_is_kept_off_its_thrower_until_it_clears_her_on_every_side(void) {
    tearDown();
    setUp();
    const uint32_t box = 1, her = BODIES - 1;
    const float speed = 6.0f, dt = 1.0f / 60.0f, half = 0.2f;
    place_everywhere(her, 4.0f, 0.2f, -3.0f);
    place_everywhere(box, 4.45f, 0.2f, -3.0f);
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), id_of(her)));
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), BODY_SYNC_ID_NONE));
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetLinearVelocity(guest.bodies[box], (b3Vec3){speed, 0.0f, 0.0f});
    side_t *sides[3] = {&guest, &host, &other};
    int kept[3] = {0, 0, 0};
    for (int i = 0; i < 60; i++) {
        tick_all();
        for (int k = 0; k < 3; k++) {
            kept[k] += b3Body_GetJointCount(sides[k]->bodies[her]) > 0 ? 1 : 0;
        }
    }
    const float s = B3_SPECULATIVE_DISTANCE;
    const int bound = (int)ceilf((half + s + (half + s) * sqrtf(3.0f)) / (speed * dt));
    const char *names[3] = {"the thrower", "the host", "the other guest"};
    for (int k = 0; k < 3; k++) {
        char what[96];
        snprintf(what, sizeof(what), "%s kept the throw off her for %d ticks (1..%d)", names[k], kept[k], bound);
        TEST_ASSERT_TRUE_MESSAGE(kept[k] >= 1 && kept[k] <= bound, what);
    }
}

/* A throw's filter is a joint in the caller's world, which outlives the seam: it goes with it. */
static void test_destroy_leaves_no_filter_in_the_world(void) {
    tearDown();
    setUp();
    const uint32_t box = 1, her = BODIES - 1;
    place_everywhere(her, 4.0f, 0.2f, -3.0f);
    place_everywhere(box, 4.45f, 0.2f, -3.0f);
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), id_of(her)));
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), BODY_SYNC_ID_NONE));
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetLinearVelocity(guest.bodies[box], (b3Vec3){6.0f, 0.0f, 0.0f});
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetJointCount(guest.bodies[her]) > 0, "no filter kept the throw off her: the case is not met");
    body_sync_destroy(guest.sync);
    guest.sync = NULL;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, b3Body_GetJointCount(guest.bodies[her]), "the destroyed seam left its filter in the world");
}

/* What the host relays of a guest's body carries its motion as the guest sent it: an honest relay
   never hands the other guests a base type that nobody set. */
static void test_a_relay_carries_the_owners_base(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, true));
    tick_all();
    tick_all();
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(other.sync, ID0, &seen) && seen.base_kinematic);
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&guest, 0, {1.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 40; i++) {
        tick_all();
        body_sync_authority_t a;
        TEST_ASSERT_TRUE(body_sync_authority(other.sync, ID0, &a));
        TEST_ASSERT_TRUE_MESSAGE(a.base_kinematic, "the relay lost the owner's base");
        TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
        TEST_ASSERT_TRUE(a.base_kinematic);
    }
}

static uint64_t mask_of(b3BodyId body) {
    b3ShapeId shape;
    b3Body_GetShapes(body, &shape, 1);
    return b3Shape_GetFilter(shape).maskBits;
}

static void drive(side_t *s, uint32_t i, b3Vec3 v) {
    TEST_ASSERT_TRUE(drive_count < 4);
    drives[drive_count++] = (drive_t){s, i, v};
}

/* A guest's throw, held until it settles, flies through where the host's character stands; on the
   thrower the throw is filtered out of her way, so the owner's path crosses her. The host holds
   the throw dynamic with the character bits on, so it strikes her there and never passes through.
   Derived bound: the two cubes' inscribed spheres (0.2 m each) overlap no deeper than the cubes
   do, and the flight reaches at most one step of travel (v dt) plus Box3D's linear slop into her
   before the contact acts. */
static void test_the_hosts_copy_of_a_guests_throw_meets_the_hosts_character(void) {
    const uint32_t c = BODIES - 1, flyer = 1;
    const float speed = 8.0f, inner = 0.2f, dt = 1.0f / 60.0f;
    const uint64_t her_bits = 0x1u;
    character_category = her_bits;
    tearDown();
    setUp();
    character_category = 0;
    side_t *sides[3] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        for (uint32_t b = 0; b < BODIES; b++) {
            b3ShapeId shape;
            b3Body_GetShapes(sides[k]->bodies[b], &shape, 1);
            b3Filter f = b3Shape_GetFilter(shape);
            f.categoryBits = b == c ? her_bits : 0x2u;
            if (sides[k] == &guest && b == flyer) {
                f.maskBits = ~her_bits;
            }
            b3Shape_SetFilter(shape, f, true);
        }
    }
    place_everywhere(flyer, 1.0f, 0.2f, -3.0f);
    place_everywhere(c, 4.0f, 0.2f, -3.0f);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    grant(&guest, id_of(flyer), BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    drive(&guest, flyer, (b3Vec3){speed, 0.0f, 0.0f});
    float nearest = INFINITY;
    int host_ticks = 0, host_bits = 0;
    for (int i = 0; i < 60; i++) {
        tick_all();
        nearest = fminf(nearest, apart(host.bodies[flyer], host.bodies[c]));
        body_sync_authority_t a;
        if (body_sync_authority(host.sync, id_of(flyer), &a) && a.seat == GUEST && a.hold == BODY_SYNC_HOLD_UNTIL_SETTLED) {
            host_ticks++;
            host_bits += (mask_of(host.bodies[flyer]) & her_bits) != 0;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[flyer]).x > 5.0f, "the owner never flew past where she stood: the case is not met");
    TEST_ASSERT_TRUE_MESSAGE(host_ticks > 0, "the host never held the throw: the case is not met");
    TEST_ASSERT_EQUAL_INT_MESSAGE(host_ticks, host_bits, "the host's copy of the throw let its character through");
    char what[96];
    snprintf(what, sizeof(what), "the throw's centre came %.3f m from hers on the host", (double)nearest);
    TEST_ASSERT_TRUE_MESSAGE(nearest >= 2.0f * inner - (speed * dt + B3_LINEAR_SLOP), what);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_worlds_at_rest_agree_and_go_quiet);
    RUN_TEST(test_a_guests_body_comes_back_moving);
    RUN_TEST(test_a_frozen_flight_goes_on_its_own_motion);
    RUN_TEST(test_a_flight_taken_back_late_keeps_the_speed_it_gained_falling);
    RUN_TEST(test_a_pose_of_an_old_grant_is_rejected);
    RUN_TEST(test_flags_and_holder_move_with_authority_and_the_hold_sets_the_type);
    RUN_TEST(test_locks_follow_the_last_owner);
    RUN_TEST(test_receive_fuzz);
    RUN_TEST(test_create_refuses_limits_too_wide_for_the_wire);
    RUN_TEST(test_carried_bodies_characters_and_relayed_flags);
    RUN_TEST(test_a_take_over_keeps_the_drawn_pose);
    RUN_TEST(test_a_claimed_body_keeps_what_the_caller_did_to_it);
    RUN_TEST(test_a_claim_goes_on_from_the_pose_the_claimant_shows);
    RUN_TEST(test_a_claim_bakes_the_drawn_offset);
    RUN_TEST(test_a_bake_never_lands_inside_this_sides_body);
    RUN_TEST(test_a_claim_bakes_on_a_mesh_ground);
    RUN_TEST(test_a_copy_is_never_driven_past_max_speed);
    RUN_TEST(test_a_copys_motion_stays_within_the_caps);
    RUN_TEST(test_a_guest_rejoining_forgets_the_relayed_timelines);
    RUN_TEST(test_a_guest_keeps_one_timeline);
    RUN_TEST(test_a_guests_body_is_dynamic_on_the_host);
    RUN_TEST(test_a_local_body_keeps_its_velocity_on_a_motion_take);
    RUN_TEST(test_a_copy_again_plays_what_came_while_it_was_local);
    RUN_TEST(test_a_copy_again_does_not_replay_old_snapshots);
    RUN_TEST(test_a_newer_ownership_is_taken_whatever_its_tick);
    RUN_TEST(test_thinning_keeps_a_data_change);
    RUN_TEST(test_a_copys_flags_never_step_back);
    RUN_TEST(test_the_host_relays_no_old_owners_state_under_a_new_owner);
    RUN_TEST(test_a_claim_waiting_takes_the_new_owners_groups_from_its_first_relay);
    RUN_TEST(test_a_late_state_of_the_old_owner_keeps_the_new_owners_groups);
    RUN_TEST(test_a_late_state_of_the_old_owner_keeps_the_groups_a_claim_waiting_took);
    RUN_TEST(test_a_claim_waiting_with_no_state_held_keeps_the_relays_groups);
    RUN_TEST(test_a_cancelled_claim_keeps_the_owners_stream);
    RUN_TEST(test_a_timed_out_claim_keeps_the_owners_stream);
    RUN_TEST(test_samples_across_a_clock_jump_bring_the_owner);
    RUN_TEST(test_a_body_bound_after_its_states_takes_the_owner_from_the_stamps);
    RUN_TEST(test_a_late_state_of_an_earlier_host_ownership_is_refused);
    RUN_TEST(test_an_announced_ownership_orders_before_its_first_state);
    RUN_TEST(test_an_announcement_alone_moves_past_the_first_ownership);
    RUN_TEST(test_a_state_from_before_the_guests_own_take_is_refused_after_it);
        RUN_TEST(test_groups_play_across_a_clock_jump);
    RUN_TEST(test_a_late_older_sample_shows_no_newer_groups_before_their_tick);
    RUN_TEST(test_groups_of_a_sleeping_body_play_across_a_clock_jump);
    RUN_TEST(test_only_taken_records_move_a_timeline);
    RUN_TEST(test_a_copy_again_keeps_its_drawn_pose);
    RUN_TEST(test_the_data_rides_in_the_handover);
    RUN_TEST(test_a_copy_reads_its_groups_at_playback_time);
    RUN_TEST(test_a_dynamic_hold_follows_its_owners_motion);
    RUN_TEST(test_a_far_dynamic_copy_is_placed_moving);
    RUN_TEST(test_a_copy_with_nothing_known_stays);
    RUN_TEST(test_a_body_bound_local_keeps_its_drawn_pose_as_a_copy);
    RUN_TEST(test_a_forced_move_while_the_claim_waits_keeps_the_owners_snapshots);

    RUN_TEST(test_a_throw_is_kept_off_its_thrower_until_it_clears_her_on_every_side);
    RUN_TEST(test_destroy_leaves_no_filter_in_the_world);
    RUN_TEST(test_a_received_holder_is_checked);
    RUN_TEST(test_a_reordered_older_state_does_not_count_a_refused_holder_again);
    RUN_TEST(test_a_relay_carries_the_owners_base);
    RUN_TEST(test_the_hosts_copy_of_a_guests_throw_meets_the_hosts_character);
    return UNITY_END();
}
