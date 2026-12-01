#include <string.h>

#include "features/body_sync/body_sync_cues.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

enum { HZ = 60, W = BODY_SYNC_CUE_WINDOW };

static const body_sync_cue_picture_t NO_PICTURE = {.known = false};

static body_sync_cue_picture_t at(uint32_t tick) { return (body_sync_cue_picture_t){.known = true, .tick = tick}; }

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
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(1, 1), 1, 1, NO_PICTURE));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 5, &a));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 6, &b));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, a, 5, 5, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, b, 6, 6, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, a, 5, 5, NO_PICTURE));
    /* One this endpoint never made. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(1, step(b.sequence, 1)), 7, 7, NO_PICTURE));
}

static void test_own_window_edge(void) {
    body_sync_cues_t c = guest(1);
    c.made = (body_sync_cue_origin_t){.any = true, .sequence = 3, .tick = 0};
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, id_of(1, step(3, -(W - 1))), 0, 0, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(1, step(3, -W)), 0, 0, NO_PICTURE));
}

static void test_a_copy_or_an_older_cue_is_seen_never_played(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 7), 100, 100, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, 7), 100, 100, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 9), 104, 104, NO_PICTURE));
    /* 8 comes after 9: playing it now would play it out of its tick order. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, 8), 102, 102, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, 9), 104, 104, NO_PICTURE));
    /* Origins are apart. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(0, 8), 3, 3, NO_PICTURE));
}

/* The host's window on a guest's cues, both ways. */
static void test_window_edges(void) {
    body_sync_cues_t c;
    TEST_ASSERT_TRUE(body_sync_cues_init(&c, 0, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 2, id_of(2, 100), 10, 10, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, W + 1)), 11, 11, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 2, id_of(2, step(100, -(W - 1))), 9, 9, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, -W)), 9, 9, NO_PICTURE));
    /* The half of the circle opposite: neither newer nor older. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, 32767)), 11, 11, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 2, id_of(2, step(100, -32767)), 11, 11, NO_PICTURE));
    /* A refusal moves nothing: the newest is still 100. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 2, id_of(2, step(100, W)), 11, 11, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 2, id_of(2, step(100, 1)), 10, 10, NO_PICTURE));
}

/* A guest takes relays from the host's ordered lane: any forward distance plays, the rest is
   seen, and nothing in the circle is refused for its distance. */
static void test_relay_window_takes_any_forward_distance(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 100), 10, 10, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, step(100, 32767)), 11, 11, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, step(100, 32766)), 11, 11, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(2, step(100, 32767 - W)), 11, 11, NO_PICTURE));
}

/* Guest 1 makes more than a window of cues the host refuses (it never relays them), then one it
   accepts: the host takes every one within her tick cap, and guest 2 plays the accepted one. */
static void test_a_relay_after_a_window_of_refused_cues_plays(void) {
    body_sync_cues_t one = guest(1), two = guest(2), host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 4, HZ));
    body_sync_cue_id_t first, id;
    TEST_ASSERT_TRUE(body_sync_cues_make(&one, 0, &first));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, first, 0, 0, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&two, 0, first, 0, 0, NO_PICTURE));
    uint32_t tick = 1;
    for (uint32_t made = 0; made < W + 100u; tick++) {
        for (uint32_t k = 0; k < one.per_tick && made < W + 100u; k++, made++) {
            TEST_ASSERT_TRUE(body_sync_cues_make(&one, tick, &id));
            TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id, tick, tick, NO_PICTURE));
        }
    }
    TEST_ASSERT_TRUE(body_sync_cues_make(&one, tick, &id));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id, tick, tick, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&two, 0, id, tick, tick, NO_PICTURE));
}

/* The host refuses a guest's cues past the cap within one of its own ticks, whatever she stamps
   them with, and takes the next tick's. */
static void test_the_host_caps_a_guests_cues_per_tick(void) {
    body_sync_cues_t host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 2, HZ));
    uint32_t played = 0;
    for (uint32_t k = 1; k <= 64; k++) {
        played += body_sync_cues_take(&host, 1, id_of(1, k), 5, 5, NO_PICTURE) == BODY_SYNC_CUE_PLAY ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(host.per_tick, played);
    /* Past the cap a cue is capped, not refused, and seen: its copy is SEEN. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&host, 1, id_of(1, 64), 5, 5, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id_of(1, 65), 6, 6, NO_PICTURE));
    /* Stamped one tick apart each, all in one host tick: still the cap. */
    played = 0;
    for (uint32_t k = 0; k < 64; k++) {
        played += body_sync_cues_take(&host, 1, id_of(1, 66 + k), 7 + k, 7, NO_PICTURE) == BODY_SYNC_CUE_PLAY ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(host.per_tick, played);
}

static void test_null_is_refused(void) {
    body_sync_cue_id_t id;
    TEST_ASSERT_FALSE(body_sync_cues_init(NULL, 0, 1, HZ));
    TEST_ASSERT_FALSE(body_sync_cues_make(NULL, 0, &id));
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_FALSE(body_sync_cues_make(&c, 0, NULL));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(NULL, 0, id_of(2, 1), 0, 0, NO_PICTURE));
    body_sync_cues_reset(NULL, 2);
}

static void test_the_window_wraps(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 65534), 1, 1, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 65535), 2, 2, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 1), 3, 3, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 65535), 2, 2, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 1), 3, 3, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 3), 4, 4, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 2), 4, 4, NO_PICTURE));
}

static void test_a_newer_cue_at_an_older_tick_is_refused(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 5), 50, 50, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&c, 0, id_of(2, 6), 49, 49, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 6), 50, 50, NO_PICTURE));
}

static void test_senders_speak_only_as_their_role_allows(void) {
    body_sync_cues_t host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(2, 1), 1, 1, NO_PICTURE)); /* for another guest */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(0, 1), 1, 1, NO_PICTURE)); /* for the host */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 3, id_of(3, 1), 1, 1, NO_PICTURE)); /* no such seat */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(1, 0), 1, 1, NO_PICTURE)); /* sequence 0 */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id_of(1, 1), 1, 1, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&host, 1, id_of(1, 1), 1, 1, NO_PICTURE));
    body_sync_cues_t g;
    TEST_ASSERT_TRUE(body_sync_cues_init(&g, 1, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&g, 2, id_of(2, 1), 1, 1, NO_PICTURE)); /* not the host */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&g, 1, id_of(0, 1), 1, 1, NO_PICTURE)); /* itself */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&g, 0, id_of(2, 1), 1, 1, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&g, 0, id_of(0, 1), 1, 1, NO_PICTURE));
}

static void test_a_seat_that_joins_again_counts_anew(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 500), 900, 900, NO_PICTURE));
    body_sync_cues_reset(&c, 2);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 1), 10, 10, NO_PICTURE));
    /* Its own seat keeps what it made. */
    body_sync_cue_id_t id;
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 1, &id));
    body_sync_cues_reset(&c, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_OWN, body_sync_cues_take(&c, 0, id, 1, 1, NO_PICTURE));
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
            body_sync_cue_verdict_t v = body_sync_cues_take(&c, 0, id_of(2, ids[n]), 1000 + n, 1000 + n, NO_PICTURE);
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
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 7), 0xFFFFFFFFu, 60, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 8), 61, 61, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 9), 62, 62, NO_PICTURE));
    body_sync_cue_id_t id;
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 0xFFFFFFFFu, &id));
    TEST_ASSERT_TRUE(body_sync_cues_make(&c, 3, &id));
    TEST_ASSERT_FALSE(body_sync_cues_make(&c, 0xFFFFFFFEu, &id));
}

/* The far bound holds two legs held to the close limit and the longest playback delay, at every
   tick rate, and stays far below half the circle. */
static void test_the_far_bound_covers_two_legs_and_the_delay(void) {
    for (uint32_t hz = 1; hz <= 1000; hz++) {
        body_sync_cues_t c;
        TEST_ASSERT_TRUE(body_sync_cues_init(&c, 1, 2, hz));
        TEST_ASSERT_TRUE(c.far_ticks >= 2u * BODY_SYNC_CUE_LAG_MAX_S * hz + BODY_SYNC_CUE_DELAY_MAX_TICKS);
        TEST_ASSERT_TRUE(c.far_ticks < 0x10000000u);
    }
}

/* A relayed cue after a stall of both legs just under the close limit, against a picture that
   waited at its newest state a delay behind: taken. Past the bound either way: FAR, and nothing
   moves, so the origin's next honest cue still plays. */
static void test_a_two_leg_stall_under_the_close_limit_plays(void) {
    body_sync_cues_t c = guest(1);
    const uint32_t picture = 100000;
    const uint32_t legs = 2u * BODY_SYNC_CUE_LAG_MAX_S * HZ;
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 1), picture + legs - 1u + BODY_SYNC_CUE_DELAY_MAX_TICKS, 10, at(picture)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 1), picture - (legs - 1u), 10, at(picture)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_FAR, body_sync_cues_take(&c, 0, id_of(3, 2), picture + c.far_ticks + 1u, 11, at(picture)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_FAR, body_sync_cues_take(&c, 0, id_of(3, 2), picture - c.far_ticks - 1u, 11, at(picture)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_FAR, body_sync_cues_take(&c, 0, id_of(3, 2), picture + 0x80000000u, 11, at(picture)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 2), picture, 11, at(picture)));
    /* A copy or an older cue changes nothing, whatever its tick. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_SEEN, body_sync_cues_take(&c, 0, id_of(3, 2), picture + 0x40000000u, 12, at(picture)));
}

/* The picture and the cue on either side of the wrap: near, so taken, both ways. */
static void test_a_cue_across_the_wrap_from_its_picture_plays(void) {
    body_sync_cues_t c = guest(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 1), 0x10u, 1, at(0xFFFFFFF0u)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(2, 2), 0x20u, 2, at(0x08u)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&c, 0, id_of(3, 1), 0xFFFFFFF0u, 1, at(0x10u)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_FAR, body_sync_cues_take(&c, 0, id_of(3, 2), 0x10u + c.far_ticks + 1u, 2, at(0x10u)));
}

/* With no picture of a seat that just joined, its first cue is taken whatever its tick. A forged
   far one orders that seat's cues only until a picture comes. */
static void test_a_tick_taken_without_a_picture_stops_ordering_once_one_comes(void) {
    body_sync_cues_t host;
    TEST_ASSERT_TRUE(body_sync_cues_init(&host, 0, 3, HZ));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id_of(1, 1), 5000, 1, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 2, id_of(2, 1), 0x7FFFFF00u, 1, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 2, id_of(2, 2), 300, 2, NO_PICTURE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 2, id_of(2, 2), 300, 3, at(290)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 2, id_of(2, 3), 299, 4, at(291)));
    /* An honest newest within the bound keeps ordering. */
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_REFUSED, body_sync_cues_take(&host, 1, id_of(1, 2), 4999, 4, at(5000)));
    TEST_ASSERT_EQUAL(BODY_SYNC_CUE_PLAY, body_sync_cues_take(&host, 1, id_of(1, 2), 5001, 4, at(5000)));
}

static body_sync_cues_t host_of(uint32_t seats) {
    body_sync_cues_t c;
    TEST_ASSERT_TRUE(body_sync_cues_init(&c, 0, seats, HZ));
    return c;
}

/* The relayed tick: the line as given at or before the host's now, cut to now past it (on the
   circle), now itself with no line. */
static void test_relay_tick_caps_at_now_and_goes_at_now_without_a_line(void) {
    body_sync_cues_t c = host_of(4);
    TEST_ASSERT_EQUAL_UINT32(1000, body_sync_cues_relay_tick(&c, 1, true, 1000, 1005));
    TEST_ASSERT_EQUAL_UINT32(1006, body_sync_cues_relay_tick(&c, 1, true, 1006u + 5000u, 1006));
    TEST_ASSERT_EQUAL_UINT32(1007, body_sync_cues_relay_tick(&c, 2, false, 12345, 1007));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFF0u, body_sync_cues_relay_tick(&c, 3, true, 0x10u, 0xFFFFFFF0u));
}

/* Per origin a relayed tick never steps back on the circle; other origins are not touched. */
static void test_relay_tick_never_steps_back_for_its_origin(void) {
    body_sync_cues_t c = host_of(4);
    TEST_ASSERT_EQUAL_UINT32(500, body_sync_cues_relay_tick(&c, 1, true, 500, 600));
    TEST_ASSERT_EQUAL_UINT32(500, body_sync_cues_relay_tick(&c, 1, true, 490, 601));
    TEST_ASSERT_EQUAL_UINT32(400, body_sync_cues_relay_tick(&c, 2, true, 400, 601));
    TEST_ASSERT_EQUAL_UINT32(520, body_sync_cues_relay_tick(&c, 1, true, 520, 602));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFF8u, body_sync_cues_relay_tick(&c, 3, true, 0xFFFFFFF8u, 0xFFFFFFFCu));
    TEST_ASSERT_EQUAL_UINT32(4, body_sync_cues_relay_tick(&c, 3, true, 4, 8));
}

/* A first stamp far behind the host's now is raised to the far bound, so it cannot hold back
   the origin's later cues as their order floor. */
static void test_relay_tick_far_behind_cannot_become_the_floor(void) {
    body_sync_cues_t c = host_of(4);
    uint32_t now = 100000;
    uint32_t first = body_sync_cues_relay_tick(&c, 1, true, now - 0x80000000u + 100u, now);
    TEST_ASSERT_TRUE((uint32_t)(now - first) <= c.far_ticks);
    uint32_t later = body_sync_cues_relay_tick(&c, 1, true, now + 200u, now + 200u);
    TEST_ASSERT_EQUAL_UINT32(now + 200u, later);
}

/* The host's own seat and a seat outside the seats keep no order (cues_make orders the host's);
   the cap still holds. A reset seat's next tick is taken as it is. */
static void test_relay_tick_own_seat_and_a_reset(void) {
    body_sync_cues_t c = host_of(3);
    TEST_ASSERT_EQUAL_UINT32(700, body_sync_cues_relay_tick(&c, 0, true, 700, 800));
    TEST_ASSERT_EQUAL_UINT32(600, body_sync_cues_relay_tick(&c, 0, true, 600, 801));
    TEST_ASSERT_EQUAL_UINT32(801, body_sync_cues_relay_tick(&c, 0, true, 900, 801));
    TEST_ASSERT_EQUAL_UINT32(50, body_sync_cues_relay_tick(&c, 7, true, 50, 60));
    TEST_ASSERT_EQUAL_UINT32(500, body_sync_cues_relay_tick(&c, 1, true, 500, 600));
    body_sync_cues_reset(&c, 1);
    TEST_ASSERT_EQUAL_UINT32(300, body_sync_cues_relay_tick(&c, 1, true, 300, 601));
}

/* An origin's clock jumps 5000 ticks while the host's line for it still runs on the old samples,
   then the line follows. Every cue goes no later than the host's now, and no further behind it
   than the line's own lag: the stale stamps hold none of the later cues back. */
static void test_a_line_behind_a_clock_jump_delays_no_later_cue(void) {
    body_sync_cues_t c = host_of(2);
    const uint32_t lag = 4, jump = 5000;
    for (uint32_t now = 1000; now < 1400; now += 10) {
        bool stale = now >= 1100 && now < 1160;
        uint32_t line = now - lag + (stale ? jump : 0u);
        uint32_t relayed = body_sync_cues_relay_tick(&c, 1, true, line, now);
        TEST_ASSERT_TRUE_MESSAGE((int32_t)(now - relayed) >= 0, "a cue relayed after the host's now");
        TEST_ASSERT_TRUE_MESSAGE((int32_t)(now - relayed) <= (int32_t)lag, "a cue held back past its line");
    }
}

/* A held cue is due once the picture reaches it on the circle, across the wrap; an unknown
   picture has nothing to wait for. */
static void test_a_held_cue_plays_when_its_picture_reaches_it(void) {
    body_sync_cues_t c = guest(1);
    body_sync_cue_held_t h;
    bool early = true;
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(2, 1), 0xFFFFFFF8u, 10, &h));
    TEST_ASSERT_FALSE(body_sync_cues_release(&c, 2, at(0xFFFFFFF0u), 11, 30, &h, &early));
    TEST_ASSERT_TRUE(body_sync_cues_release(&c, 2, at(0x4u), 12, 30, &h, &early));
    TEST_ASSERT_FALSE(early);
    TEST_ASSERT_EQUAL_UINT16(1, h.id.sequence);
    TEST_ASSERT_FALSE(body_sync_cues_release(&c, 2, at(0x4u), 12, 30, &h, &early));
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(3, 1), 500, 20, &h));
    TEST_ASSERT_TRUE(body_sync_cues_release(&c, 3, NO_PICTURE, 20, 30, &h, &early));
    TEST_ASSERT_FALSE(early);
    TEST_ASSERT_TRUE(body_sync_cues_due(NO_PICTURE, 0x80000000u));
    TEST_ASSERT_TRUE(body_sync_cues_due(at(7), 7));
    TEST_ASSERT_FALSE(body_sync_cues_due(at(7), 8));
}

/* Past the wait a held cue plays early, and an origin's cues play in the order held: one due
   behind one that is not waits for it. */
static void test_a_held_cue_past_its_wait_plays_early_in_order(void) {
    body_sync_cues_t c = guest(1);
    body_sync_cue_held_t h;
    bool early = false;
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(2, 1), 100, 0, &h));
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(2, 2), 100, 5, &h));
    TEST_ASSERT_FALSE(body_sync_cues_release(&c, 2, at(50), 29, 30, &h, &early));
    TEST_ASSERT_TRUE(body_sync_cues_release(&c, 2, at(50), 30, 30, &h, &early));
    TEST_ASSERT_TRUE(early);
    TEST_ASSERT_EQUAL_UINT16(1, h.id.sequence);
    TEST_ASSERT_FALSE(body_sync_cues_release(&c, 2, at(50), 30, 30, &h, &early));
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(3, 1), 200, 40, &h));
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(3, 2), 100, 40, &h));
    TEST_ASSERT_FALSE_MESSAGE(body_sync_cues_release(&c, 3, at(150), 41, 30, &h, &early), "a later cue played before an older one");
}

/* One origin's flood pushes out only its own oldest; another origin's held cue stays and plays
   on time. An own or unknown origin is never held. A reset drops only that seat's. */
static void test_a_flood_of_one_origin_pushes_out_only_its_own(void) {
    body_sync_cues_t c = guest(1);
    body_sync_cue_held_t h;
    bool early = true;
    const body_sync_cue_held_t *held;
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(0, 1), 1000, 0, &h));
    for (uint32_t k = 1; k <= BODY_SYNC_CUE_HOLD_PER_ORIGIN; k++) {
        TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(2, k), 2000, 1, &h));
    }
    for (uint32_t k = 1; k <= 3u * BODY_SYNC_CUE_HOLD_PER_ORIGIN; k++) {
        TEST_ASSERT_TRUE(body_sync_cues_hold(&c, id_of(2, BODY_SYNC_CUE_HOLD_PER_ORIGIN + k), 2000, 2, &h));
        TEST_ASSERT_EQUAL_UINT8(2, h.id.origin);
        TEST_ASSERT_EQUAL_UINT16(k, h.id.sequence);
    }
    TEST_ASSERT_EQUAL_UINT32(1, body_sync_cues_held(&c, 0, &held));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_CUE_HOLD_PER_ORIGIN, body_sync_cues_held(&c, 2, &held));
    TEST_ASSERT_TRUE(body_sync_cues_release(&c, 0, at(1000), 3, 30, &h, &early));
    TEST_ASSERT_FALSE(early);
    TEST_ASSERT_TRUE(body_sync_cues_hold(&c, id_of(1, 1), 5, 3, &h));
    TEST_ASSERT_EQUAL_UINT8(1, h.id.origin);
    TEST_ASSERT_TRUE(body_sync_cues_hold(&c, id_of(9, 1), 5, 3, &h));
    TEST_ASSERT_FALSE(body_sync_cues_hold(&c, id_of(3, 1), 5, 3, &h));
    body_sync_cues_reset(&c, 2);
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_cues_held(&c, 2, &held));
    TEST_ASSERT_EQUAL_UINT32(1, body_sync_cues_held(&c, 3, &held));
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
    RUN_TEST(test_the_far_bound_covers_two_legs_and_the_delay);
    RUN_TEST(test_a_two_leg_stall_under_the_close_limit_plays);
    RUN_TEST(test_a_cue_across_the_wrap_from_its_picture_plays);
    RUN_TEST(test_a_tick_taken_without_a_picture_stops_ordering_once_one_comes);
    RUN_TEST(test_relay_tick_caps_at_now_and_goes_at_now_without_a_line);
    RUN_TEST(test_relay_tick_never_steps_back_for_its_origin);
    RUN_TEST(test_relay_tick_own_seat_and_a_reset);
    RUN_TEST(test_relay_tick_far_behind_cannot_become_the_floor);
    RUN_TEST(test_a_line_behind_a_clock_jump_delays_no_later_cue);
    RUN_TEST(test_a_held_cue_plays_when_its_picture_reaches_it);
    RUN_TEST(test_a_held_cue_past_its_wait_plays_early_in_order);
    RUN_TEST(test_a_flood_of_one_origin_pushes_out_only_its_own);
    return UNITY_END();
}
