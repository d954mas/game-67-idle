#include <string.h>

#include "features/body_sync/body_sync_cues.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

enum { HZ = 60, W = BODY_SYNC_CUE_WINDOW };

static body_sync_cue_id_t id_of(uint8_t origin, uint32_t sequence) {
    return (body_sync_cue_id_t){.origin = origin, .sequence = (uint16_t)sequence};
}

/* `sequence` moved `steps` along the circle that skips 0. */
static uint16_t step(uint16_t sequence, int32_t steps) {
    int32_t v = ((int32_t)sequence - 1 + steps) % 65535;
    return (uint16_t)((v < 0 ? v + 65535 : v) + 1);
}

static body_sync_cues_t guest(uint8_t seat) {
    body_sync_cues_t c;
    TEST_ASSERT_TRUE(body_sync_cues_init(&c, seat, 4, HZ));
    return c;
}

static void test_init_refuses_what_is_out_of_range(void) {
    body_sync_cues_t c;
    TEST_ASSERT_FALSE(body_sync_cues_init(&c, 2, 2, HZ));
    TEST_ASSERT_FALSE(body_sync_cues_init(&c, 0, 0, HZ));
    TEST_ASSERT_FALSE(body_sync_cues_init(&c, 0, BODY_SYNC_SEATS_MAX + 1, HZ));
    TEST_ASSERT_FALSE(body_sync_cues_init(&c, 0, 2, 0));
    TEST_ASSERT_FALSE(body_sync_cues_init(&c, 0, 2, 1001));
    TEST_ASSERT_TRUE(body_sync_cues_init(&c, 0, 2, 1000));
    TEST_ASSERT_TRUE(c.per_tick >= 1);
}

/* The window holds the cues an origin can make while one of its records is on its way. */
static void test_the_tick_cap_keeps_the_lag_inside_the_window(void) {
    for (uint32_t hz = 1; hz <= 1000; hz++) {
        body_sync_cues_t c;
        TEST_ASSERT_TRUE(body_sync_cues_init(&c, 1, 2, hz));
        TEST_ASSERT_TRUE(c.per_tick >= 1);
        TEST_ASSERT_TRUE((uint64_t)c.per_tick * hz * BODY_SYNC_CUE_LAG_MAX_S <= W);
    }
    TEST_ASSERT_TRUE(2u * W < 65535u);
}

static void test_make_counts_and_caps_a_tick(void) {
    body_sync_cues_t c = guest(1);
    body_sync_cue_id_t id;
    uint16_t last = 0;
    for (uint32_t i = 0; i < c.per_tick; i++) {
        TEST_ASSERT_TRUE(body_sync_cues_make(&c, 10, &id));
        TEST_ASSERT_EQUAL_UINT8(1, id.origin);
        TEST_ASSERT_TRUE(id.sequence > last);
        last = id.sequence;
    }
    TEST_ASSERT_FALSE(body_sync_cues_make(&c, 10, &id));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 11, &id));
    TEST_ASSERT_FALSE(body_sync_cues_make(&c, 9, &id));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 11, &id));
}

static void test_make_skips_zero_at_the_wrap(void) {
    body_sync_cues_t c = guest(1);
    body_sync_cue_id_t id;
    c.made = (body_sync_cue_origin_t){.any = true, .sequence = 65535, .tick = 0};
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 1, &id));
    TEST_ASSERT_EQUAL_UINT16(1, id.sequence);
}

static void test_own_cue_coming_back_is_own_and_never_plays(void) {
    body_sync_cues_t c = guest(1);
    body_sync_cue_id_t a, b;
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(1, 1), 1, 1));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 5, &a));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 6, &b));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, a, 5, 5));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, b, 6, 6));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, a, 5, 5));
    /* One this endpoint never made. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(1, step(b.sequence, 1)), 7, 7));
}

static void test_own_window_edge(void) {
    body_sync_cues_t c = guest(1);
    c.made = (body_sync_cue_origin_t){.any = true, .sequence = 3, .tick = 0};
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, id_of(1, step(3, -(W - 1))), 0, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(1, step(3, -W)), 0, 0));
}

static void test_a_copy_or_an_older_cue_is_seen_never_played(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 7), 100, 100));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, 7), 100, 100));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 9), 104, 104));
    /* 8 comes after 9: playing it now would play it out of its tick order. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, 8), 102, 102));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, 9), 104, 104));
    /* Origins are apart. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(0, 8), 3, 3));
}

/* The host's window on a guest's cues, both ways. */
static void test_window_edges(void) {
    body_sync_cues_t c;
    TEST_ASSERT_TRUE(body_sync_cues_init(&c, 0, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 2, id_of(2, 100), 10, 10));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, W + 1)), 11, 11));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 2, id_of(2, step(100, -(W - 1))), 9, 9));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, -W)), 9, 9));
    /* The half of the circle opposite: neither newer nor older. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, 32767)), 11, 11));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, -32767)), 11, 11));
    /* A refusal moves nothing: the newest is still 100. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 2, id_of(2, step(100, W)), 11, 11));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 2, id_of(2, step(100, 1)), 10, 10));
}

/* A guest takes relays from the host's ordered lane: any forward distance plays, the rest is
   seen, and nothing in the circle is refused for its distance. */
static void test_relay_window_takes_any_forward_distance(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 100), 10, 10));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, step(100, 32767)), 11, 11));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, step(100, 32766)), 11, 11));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, step(100, 32767 - W)), 11, 11));
}

/* Guest 1 makes more than a window of cues the host refuses (it never relays them), then one it
   accepts: the host takes every one within her tick cap, and guest 2 plays the accepted one. */
static void test_a_relay_after_a_window_of_refused_cues_plays(void) {
    body_sync_cues_t one = guest(1), two = guest(2), host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 4, HZ));
    body_sync_cue_id_t first, id;
    TEST_ASSERT_TRUE(body_sync_cues_make(&one, 0, &first));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, first, 0, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&two, 0, first, 0, 0));
    uint32_t tick = 1;
    for (uint32_t made = 0; made < W + 100u; tick++) {
        for (uint32_t k = 0; k < one.per_tick && made < W + 100u; k++, made++) {
            TEST_ASSERT_TRUE(body_sync_cues_make(&one, tick, &id));
            TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id, tick, tick));
        }
    }
    TEST_ASSERT_TRUE(body_sync_cues_make(&one, tick, &id));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id, tick, tick));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&two, 0, id, tick, tick));
}

/* The host refuses a guest's cues past the cap within one of its own ticks, whatever she stamps
   them with, and takes the next tick's. */
static void test_the_host_caps_a_guests_cues_per_tick(void) {
    body_sync_cues_t host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 2, HZ));
    uint32_t played = 0;
    for (uint32_t k = 1; k <= 64; k++) {
        played += body_sync_cues_take(&host, 1, id_of(1, k), 5, 5) == BODY_SYNC_CUE_PLAY ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(host.per_tick, played);
    /* Past the cap a cue is capped, not refused, and seen: its copy is SEEN. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&host, 1, id_of(1, 64), 5, 5));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id_of(1, 65), 6, 6));
    /* Stamped one tick apart each, all in one host tick: still the cap. */
    played = 0;
    for (uint32_t k = 0; k < 64; k++) {
        played += body_sync_cues_take(&host, 1, id_of(1, 66 + k), 7 + k, 7) == BODY_SYNC_CUE_PLAY ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(host.per_tick, played);
}

static void test_null_is_refused(void) {
    body_sync_cue_id_t id;
    TEST_ASSERT_FALSE(body_sync_cues_init(NULL, 0, 1, HZ));
    TEST_ASSERT_FALSE(body_sync_cues_make(NULL, 0, &id));
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_FALSE(body_sync_cues_make(&c, 0, NULL));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(NULL, 0, id_of(2, 1), 0, 0));
    body_sync_cues_reset(NULL, 2);
}

static void test_the_window_wraps(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 65534), 1, 1));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 65535), 2, 2));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 1), 3, 3));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 65535), 2, 2));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 1), 3, 3));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 3), 4, 4));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 2), 4, 4));
}

static void test_a_newer_cue_at_an_older_tick_is_refused(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 5), 50, 50));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(2, 6), 49, 49));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 6), 50, 50));
}

static void test_senders_speak_only_as_their_role_allows(void) {
    body_sync_cues_t host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(2, 1), 1, 1)); /* for another guest */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(0, 1), 1, 1)); /* for the host */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 3, id_of(3, 1), 1, 1)); /* no such seat */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(1, 0), 1, 1)); /* sequence 0 */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id_of(1, 1), 1, 1));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&host, 1, id_of(1, 1), 1, 1));
    body_sync_cues_t g;
    TEST_ASSERT_TRUE(body_sync_cues_init(&g, 1, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&g, 2, id_of(2, 1), 1, 1)); /* not the host */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&g, 1, id_of(0, 1), 1, 1)); /* itself */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&g, 0, id_of(2, 1), 1, 1));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&g, 0, id_of(0, 1), 1, 1));
}

static void test_a_seat_that_joins_again_counts_anew(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 500), 900, 900));
    body_sync_cues_reset(&c, 2);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 1), 10, 10));
    /* Its own seat keeps what it made. */
    body_sync_cue_id_t id;
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 1, &id));
    body_sync_cues_reset(&c, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, id, 1, 1));
}

/* A lane that doubles, delays and reorders: whatever comes, what plays runs strictly forward,
   each cue at most once, and with every copy delivered each cue plays exactly once when the
   originals arrive in order. */
static void test_a_doubling_reordering_lane_plays_each_once_in_order(void) {
    body_sync_cues_t c = guest(1);
    uint32_t played[64] = {0};
    int32_t last = -1;
    uint32_t seq = 65530; /* across the wrap */
    uint16_t ids[40];
    for (uint32_t i = 0; i < 40; i++) {
        ids[i] = step((uint16_t)seq, (int32_t)i);
    }
    /* Each original in order, followed by copies of the last three in shuffled order. */
    for (uint32_t i = 0; i < 40; i++) {
        uint32_t deliver[4] = {i, i >= 2 ? i - 2 : i, i, i >= 1 ? i - 1 : i};
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t n = deliver[k];
            body_sync_cue_verdict_t v = body_sync_cues_take(&c, 0, id_of(2, ids[n]), 1000 + n, 1000 + n);
            TEST_ASSERT_NOT_EQUAL(BODY_SYNC_CUE_REFUSED, v);
            if (v == BODY_SYNC_CUE_PLAY) {
                TEST_ASSERT_TRUE((int32_t)n > last);
                last = (int32_t)n;
                played[n]++;
            }
        }
    }
    for (uint32_t i = 0; i < 40; i++) {
        TEST_ASSERT_EQUAL_UINT32(1, played[i]);
    }
}

/* Ticks compare on their 32-bit circle: a cue stamped 0xFFFFFFFF is one tick before 0, so it
   blocks nothing after it; a plain compare would refuse every later cue of that origin. */
static void test_a_cue_at_the_last_tick_blocks_nothing_after_it(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 7), 0xFFFFFFFFu, 60));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 8), 61, 61));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 9), 62, 62));
    body_sync_cue_id_t id;
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 0xFFFFFFFFu, &id));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 3, &id));
    TEST_ASSERT_FALSE(body_sync_cues_make(&c, 0xFFFFFFFEu, &id));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_init_refuses_what_is_out_of_range);
    RUN_TEST(test_the_tick_cap_keeps_the_lag_inside_the_window);
    RUN_TEST(test_make_counts_and_caps_a_tick);
    RUN_TEST(test_make_skips_zero_at_the_wrap);
    RUN_TEST(test_own_cue_coming_back_is_own_and_never_plays);
    RUN_TEST(test_own_window_edge);
    RUN_TEST(test_a_copy_or_an_older_cue_is_seen_never_played);
    RUN_TEST(test_window_edges);
    RUN_TEST(test_relay_window_takes_any_forward_distance);
    RUN_TEST(test_a_relay_after_a_window_of_refused_cues_plays);
    RUN_TEST(test_the_host_caps_a_guests_cues_per_tick);
    RUN_TEST(test_null_is_refused);
    RUN_TEST(test_the_window_wraps);
    RUN_TEST(test_a_newer_cue_at_an_older_tick_is_refused);
    RUN_TEST(test_senders_speak_only_as_their_role_allows);
    RUN_TEST(test_a_seat_that_joins_again_counts_anew);
    RUN_TEST(test_a_doubling_reordering_lane_plays_each_once_in_order);
    RUN_TEST(test_a_cue_at_the_last_tick_blocks_nothing_after_it);
    return UNITY_END();
}
