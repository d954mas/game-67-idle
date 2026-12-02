#include "coop_test_world.h"
#include "features/net_link/net_link_transport.h"
#include "unity.h"

#include <string.h>

/* A stopped process, a guest that stops reading, a guest that floods: what the session does on
   its own, whatever the game sends. */

void setUp(void) {}
void tearDown(void) {}

static coop_world_t world;

enum { BUILD = 9, GUEST_ID = 5101, OTHER_ID = 5102 };

static coop_side_config_t host_side(void) { return (coop_side_config_t){.seats = 4, .build_key = BUILD, .keep_seats = true}; }

static coop_side_config_t guest_side(uint64_t identity) { return (coop_side_config_t){.identity = identity, .player_key = 1, .build_key = BUILD}; }

static const coop_logged_t *host_left(uint8_t seat) { return coop_log_find(&world.host_log, COOP_EVENT_SEAT_LEFT, seat); }

static uint8_t welcomed_seat(int guest) {
    const coop_logged_t *welcome = coop_log_find(&world.guest_log[guest], COOP_EVENT_WELCOME, COOP_SEAT_NONE);
    TEST_ASSERT_NOT_NULL_MESSAGE(welcome, "guest was not welcomed");
    return welcome->event.seat;
}

static coop_seat_stats_t host_stats_of(uint8_t seat) {
    coop_seat_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    TEST_ASSERT_TRUE(coop_session_seat_stats(world.host, seat, &stats));
    return stats;
}

/* Each side sends one small state packet a tick to each path, as a game would. */
static void send_state(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    coop_session_t *session = side == COOP_WORLD_HOST ? w->host : w->guest[side];
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        if (coop_session_seated(session, seat) && seat != coop_session_seat(session)) {
            (void)coop_session_send_state(session, seat, payload, sizeof(payload), NULL);
        }
    }
}

static void seat_one(uint64_t seed, const net_link_sim_config_t *config) {
    coop_world_open(&world, seed, 2, config);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 0.5);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
}

static void test_a_guest_stalled_shorter_than_the_timeout_keeps_its_seat(void) {
    seat_one(1, NULL);
    uint32_t received = host_stats_of(1).state_received;
    world.frozen = 1U;
    coop_world_run(&world, (double)COOP_SILENCE_TIMEOUT_DEFAULT_S / 3.0);
    world.frozen = 0;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    TEST_ASSERT_TRUE(host_stats_of(1).state_received > received);
    coop_world_close(&world);
}

/* A guest whose link kept only the first packets of its stall: the round trip the host measures
   after it stays the path's, not the stall's. */
static void test_a_stalled_side_offers_no_round_trip_sample_for_what_waited(void) {
    net_link_sim_config_t short_queue = {.queue_messages = 64};
    seat_one(8, &short_queue);
    coop_world_run(&world, 1.0);
    float before = host_stats_of(1).rtt_ms;
    TEST_ASSERT_TRUE(before >= 0.0F);
    world.frozen = 1U;
    coop_world_run(&world, 3.0);
    world.frozen = 0;
    coop_world_run(&world, 0.5);
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    TEST_ASSERT_TRUE(host_stats_of(1).rtt_ms < before + 100.0F);
    coop_world_close(&world);
}

static void test_a_guest_stalled_past_the_timeout_is_closed_with_timeout_and_returns_to_its_seat(void) {
    seat_one(2, NULL);
    world.on_tick = NULL; /* the logs keep only the first events */
    world.frozen = 1U;
    coop_world_run(&world, 2.0 * (double)COOP_SILENCE_TIMEOUT_DEFAULT_S);
    const coop_logged_t *left = host_left(1);
    TEST_ASSERT_NOT_NULL(left);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_TIMEOUT, left->event.reason);
    TEST_ASSERT_TRUE(left->event.kept);
    world.frozen = 0;
    coop_world_run(&world, 0.5);
    const coop_logged_t *closed = coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE);
    TEST_ASSERT_NOT_NULL(closed);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_TIMEOUT, closed->event.reason);
    /* The player comes back with a new connection and finds its seat. */
    coop_world_drop(&world, 0);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_world_close(&world);
}

static void test_a_guest_whose_host_went_silent_closes_with_timeout(void) {
    seat_one(3, NULL);
    world.on_tick = NULL;
    /* The host's process stops: the guest keeps stepping and hears nothing. */
    coop_session_t *host = world.host;
    world.host = NULL;
    coop_world_run(&world, 2.0 * (double)COOP_SILENCE_TIMEOUT_DEFAULT_S);
    world.host = host;
    const coop_logged_t *closed = coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE);
    TEST_ASSERT_NOT_NULL(closed);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_TIMEOUT, closed->event.reason);
    coop_world_close(&world);
}

/* The host sends a record a tick to a guest that never reads: it must close the guest before
   its own sends meet a full queue. */
static void test_a_guest_that_stops_reading_is_closed_before_its_queue_fills(void) {
    seat_one(4, NULL);
    world.on_tick = NULL;
    world.deaf = 1U;
    static uint8_t record[1000];
    bool full = false;
    for (int step = 0; step < 60 * 30 && coop_session_seated(world.host, 1); step++) {
        coop_world_step(&world);
        coop_session_t *host = world.host;
        if (coop_session_seated(host, 1)) {
            full |= coop_session_send_record(host, 1, record, sizeof(record)) == COOP_SEND_FULL;
        }
    }
    TEST_ASSERT_FALSE(full);
    coop_world_step(&world);
    const coop_logged_t *left = host_left(1);
    TEST_ASSERT_NOT_NULL(left);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_STALLED, left->event.reason);
    TEST_ASSERT_TRUE(left->event.kept);
    coop_world_close(&world);
}

/* A guest that keeps sending but never reads, and a host with almost nothing reliable for it:
   the queue never fills, so the age of what waits judges it. */
static void test_a_deaf_guest_is_closed_with_stalled_once_nothing_was_taken_for_the_timeout(void) {
    seat_one(5, NULL);
    world.on_tick = NULL; /* the guest's session still sends its empty packets: it is heard */
    world.deaf = 1U;
    static const uint8_t record[16] = {0};
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, sizeof(record)));
    coop_world_run(&world, (double)COOP_SILENCE_TIMEOUT_DEFAULT_S / 2.0);
    TEST_ASSERT_NULL(host_left(1));
    coop_world_run(&world, (double)COOP_SILENCE_TIMEOUT_DEFAULT_S);
    const coop_logged_t *left = host_left(1);
    TEST_ASSERT_NOT_NULL(left);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_STALLED, left->event.reason);
    coop_world_close(&world);
}

/* Every guest sends as fast as the link takes: the host's game gets a bounded number of state
   events, the flood is counted, nobody is closed, and an honest guest loses nothing. */
static uint32_t flood_per_tick;
static void flood(void *context, coop_world_t *w, int side) {
    send_state(context, w, side);
    static const uint8_t payload[4] = {9, 9, 9, 9};
    for (uint32_t i = 0; side == 0 && i < flood_per_tick; i++) {
        (void)coop_session_send_state(w->guest[0], COOP_SEAT_HOST, payload, sizeof(payload), NULL);
    }
}

static void test_a_flooding_guest_reaches_the_game_at_a_bounded_rate(void) {
    net_link_sim_config_t roomy = {.queue_messages = 8192, .unreliable_queue_bytes = 1U << 20};
    seat_one(6, &roomy);
    coop_side_config_t other = guest_side(OTHER_ID);
    coop_world_join(&world, 1, &other);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_EQUAL_UINT8(2, welcomed_seat(1));
    coop_seat_stats_t flooder0 = host_stats_of(1), honest0 = host_stats_of(2);
    flood_per_tick = 4U * COOP_STATE_PER_TICK_DEFAULT;
    world.on_tick = flood;
    const uint32_t ticks = 120;
    for (uint32_t t = 0; t < ticks; t++) {
        coop_world_step(&world);
    }
    coop_seat_stats_t flooder = host_stats_of(1), honest = host_stats_of(2);
    uint32_t taken = (flooder.state_received - flooder0.state_received) + (flooder.state_stale - flooder0.state_stale);
    TEST_ASSERT_TRUE(taken <= (ticks + COOP_STATE_BURST_TICKS) * COOP_STATE_PER_TICK_DEFAULT);
    TEST_ASSERT_TRUE(flooder.state_flooded > flooder0.state_flooded);
    TEST_ASSERT_EQUAL_UINT32(honest0.state_flooded, honest.state_flooded);
    TEST_ASSERT_TRUE(honest.state_received - honest0.state_received >= ticks - 2U);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    coop_world_close(&world);
}

static void test_a_silence_timeout_out_of_range_is_refused(void) {
    coop_world_open(&world, 7, 1, NULL);
    net_link_t *link = net_link_sim_host(world.sim, 1, 1);
    coop_session_config_t config = {.link = link, .seats = 2, .tick_hz = 60, .silence_timeout_s = 0.5F};
    TEST_ASSERT_NULL(coop_session_host(&config));
    config.silence_timeout_s = 7200.0F;
    TEST_ASSERT_NULL(coop_session_host(&config));
    config.silence_timeout_s = 10.0F;
    TEST_ASSERT_NULL(coop_session_config_error(&config, true));
    coop_session_t *session = coop_session_host(&config);
    TEST_ASSERT_NOT_NULL(session);
    coop_session_destroy(session);
    /* A link that ends a silent peer itself must outlast the session's judgement, the default
       one included. */
    link->timeout_s = 10.0F;
    TEST_ASSERT_NOT_NULL(coop_session_config_error(&config, true));
    TEST_ASSERT_NULL(coop_session_host(&config));
    config.silence_timeout_s = 0.0F;
    TEST_ASSERT_NULL(coop_session_host(&config));
    link->timeout_s = 2.0F * COOP_SILENCE_TIMEOUT_DEFAULT_S;
    session = coop_session_host(&config);
    TEST_ASSERT_NOT_NULL(session);
    coop_session_destroy(session);
    net_link_destroy(link);
    coop_world_close(&world);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_guest_stalled_shorter_than_the_timeout_keeps_its_seat);
    RUN_TEST(test_a_stalled_side_offers_no_round_trip_sample_for_what_waited);
    RUN_TEST(test_a_guest_stalled_past_the_timeout_is_closed_with_timeout_and_returns_to_its_seat);
    RUN_TEST(test_a_guest_whose_host_went_silent_closes_with_timeout);
    RUN_TEST(test_a_guest_that_stops_reading_is_closed_before_its_queue_fills);
    RUN_TEST(test_a_deaf_guest_is_closed_with_stalled_once_nothing_was_taken_for_the_timeout);
    RUN_TEST(test_a_flooding_guest_reaches_the_game_at_a_bounded_rate);
    RUN_TEST(test_a_silence_timeout_out_of_range_is_refused);
    return UNITY_END();
}
