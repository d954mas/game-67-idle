#include "coop_session_internal.h"
#include "coop_test_world.h"
#include "features/coop_net/coop_pace.h"
#include "features/net_link/net_link_transport.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

/* A stopped process, a guest that stops reading, a guest that floods: what the session does on
   its own, whatever the game sends. */

void setUp(void) {}
void tearDown(void) {}

static coop_world_t world;

#define STALL_RATE(session, pace) coop_session_stall_rate_min(session, pace)
#define STATE_QUEUE_MAX(session) coop_session_state_queue_max(session)

enum { BUILD = 9, GUEST_ID = 5101, OTHER_ID = 5102 };

static coop_side_config_t host_side(void) { return (coop_side_config_t){.seats = 4, .build_key = BUILD, .keep_seats = true}; }

static coop_side_config_t guest_side(uint64_t identity) { return (coop_side_config_t){.identity = identity, .player_key = 1, .build_key = BUILD}; }

static const coop_logged_t *host_left(uint8_t seat) { return coop_log_find(&world.host_log, COOP_EVENT_SEAT_LEFT, seat); }

static uint8_t welcomed_seat(int guest) {
    const coop_logged_t *welcome = coop_log_find(&world.guest_log[guest], COOP_EVENT_WELCOME, COOP_SEAT_NONE);
    TEST_ASSERT_NOT_NULL_MESSAGE(welcome, "guest was not welcomed");
    return welcome->event.seat;
}

static coop_world_t *world_with(uint64_t seed, uint32_t capacity, uint32_t max_reliable, float delay_ms);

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

/* More largest records in one tick than a three-message link holds: the extra ones are refused
   with FULL and not sent, the guest stays seated, and those taken arrive in order. */
static void test_records_past_the_links_room_are_refused_not_fatal(void) {
    world_with(4, 3U * 16384U, 16384, 20.0F);
    static uint8_t record[16384];
    uint32_t largest = coop_session_record_max(world.host);
    uint32_t taken = 0, refused = 0;
    for (uint8_t i = 0; i < 5; i++) {
        record[0] = i;
        coop_send_result_t result = coop_session_send_record(world.host, 1, record, largest);
        taken += result == COOP_SEND_OK ? 1U : 0U;
        refused += result == COOP_SEND_FULL ? 1U : 0U;
    }
    TEST_ASSERT_TRUE(taken >= 1 && refused >= 2 && taken + refused == 5);
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    coop_world_run(&world, 2.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_EQUAL_UINT32(taken, coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD));
    for (uint32_t i = 0; i < taken; i++) {
        const coop_logged_t *got = NULL;
        uint32_t seen = 0;
        for (uint32_t k = 0; k < world.guest_log[0].count && k < COOP_WORLD_LOG; k++) {
            if (world.guest_log[0].items[k].event.type == COOP_EVENT_RECORD && seen++ == i) {
                got = &world.guest_log[0].items[k];
            }
        }
        TEST_ASSERT_NOT_NULL(got);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)i, got->data[0]);
    }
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

static coop_world_t *world_with(uint64_t seed, uint32_t capacity, uint32_t max_reliable, float delay_ms) {
    net_link_sim_config_t config = {.reliable_queue_bytes = capacity, .max_reliable_bytes = max_reliable};
    coop_world_open(&world, seed, 2, &config);
    coop_side_config_t host = host_side();
    host.baseline_max = 1U << 18;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = 1U << 18;
    coop_world_join(&world, 0, &guest);
    net_link_conditions_t path = {.delay_ms = delay_ms};
    coop_world_conditions(&world, 0, &path, &path);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    return &world;
}

/* Three largest records at once, to a guest that reads: the queue it never had a chance to drain
   is no stall. */
static void test_an_honest_burst_of_largest_records_is_no_stall(void) {
    world_with(11, 65536, 16384, 50.0F);
    static uint8_t record[16384];
    uint32_t largest = coop_session_record_max(world.host);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, largest));
    }
    coop_world_run(&world, 2.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    coop_world_close(&world);
}

/* A guest that joins a host already running longer than the silence timeout is judged from its
   seating, not from the host's clock origin. */
static void test_a_fresh_join_on_a_long_running_host_is_no_stall(void) {
    net_link_sim_config_t config = {0};
    coop_world_open(&world, 12, 2, &config);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_world_run(&world, 2.0 * (double)COOP_SILENCE_TIMEOUT_DEFAULT_S);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    net_link_conditions_t path = {.delay_ms = 50.0F};
    coop_world_conditions(&world, 0, &path, &path);
    world.on_tick = send_state;
    coop_world_run(&world, 2.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    coop_world_close(&world);
}

/* A baseline larger than the link's queue, on a link of 64 KB: it flows by its own ceiling and is
   no stall. */
static void test_a_baseline_on_a_small_link_is_no_stall(void) {
    world_with(13, 65536, 16384, 50.0F);
    static uint8_t baseline[200000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    coop_world_run(&world, 6.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NOT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE));
    coop_world_close(&world);
}

/* The host's own stall longer than its silence timeout, then a record: the guest never had a
   chance to take it, so its age starts over. */
static void test_the_hosts_own_stall_is_no_guests_stall(void) {
    net_link_sim_config_t config = {0};
    coop_world_open(&world, 14, 2, &config);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = 60.0F;
    coop_world_join(&world, 0, &guest);
    net_link_conditions_t path = {.delay_ms = 50.0F};
    coop_world_conditions(&world, 0, &path, &path);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    coop_session_t *host_session = world.host;
    world.host = NULL;
    coop_world_run(&world, 10.0);
    world.host = host_session;
    static const uint8_t record[32] = {0};
    coop_world_step(&world);
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, sizeof(record)));
    coop_world_run(&world, 1.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    coop_world_close(&world);
}

/* A slow channel with records crawling over it is no stall while the host's state packets still
   come through within the timeout: two largest records on a link of three at 1000 B/s take half
   a minute, inside the default timeout. A baseline on that link never meets FULL either. */
static void test_a_slow_channel_is_never_a_stall(void) {
    world_with(15, 3U * 16384U, 16384, 10.0F);
    net_link_conditions_t slow = {.delay_ms = 10.0F, .rate_bytes_per_s = 1000};
    net_link_conditions_t back = {.delay_ms = 10.0F};
    coop_world_conditions(&world, 0, &back, &slow);
    static uint8_t record[16384];
    uint32_t largest = coop_session_record_max(world.host);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, largest));
    }
    coop_world_run(&world, 40.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_EQUAL_UINT32(2, coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD));
    coop_world_close(&world);

    world_with(16, 3U * 16384U, 16384, 50.0F);
    static uint8_t baseline[200000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    coop_world_run(&world, 8.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NOT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE));
    coop_world_close(&world);
}

/* A seat starts with its burst allowance: the host's first packets behind the welcome are read. */
static void test_a_fresh_seat_reads_its_first_state_packets(void) {
    seat_one(16, NULL);
    coop_seat_stats_t guest_side_stats;
    TEST_ASSERT_TRUE(coop_session_seat_stats(world.guest[0], COOP_SEAT_HOST, &guest_side_stats));
    TEST_ASSERT_EQUAL_UINT32(0, guest_side_stats.state_flooded);
    TEST_ASSERT_EQUAL_UINT32(0, host_stats_of(1).state_flooded);
    coop_world_close(&world);
}

/* The allowance counts exactly at any scale: after a long gap at the highest tick rate each
   packet still costs one, and the first set_time grants nothing for the clock's origin. */
static void test_the_flood_allowance_counts_exactly_after_a_long_gap(void) {
    coop_world_open(&world, 17, 1, NULL);
    net_link_t *link = net_link_sim_host(world.sim, 1, 1);
    coop_session_config_t config = {.link = link, .seats = 2, .tick_hz = 65535};
    coop_session_t *session = coop_session_host(&config);
    TEST_ASSERT_NOT_NULL(session);
    coop_session_set_time(session, 20000.0);
    double first = (double)session->seat[1].state_credit;
    TEST_ASSERT_TRUE(first <= (double)(COOP_STATE_PER_TICK_DEFAULT * COOP_STATE_BURST_TICKS));
    coop_session_set_time(session, 20016.0);
    double before = (double)session->seat[1].state_credit;
    coop_wire_msg_t msg = {.kind = COOP_WIRE_STATE, .number = 1, .tick = 5};
    coop_seat_take_state(session, &session->seat[1], &msg, 1);
    TEST_ASSERT_TRUE((double)session->seat[1].state_credit == before - 1.0);
    coop_session_destroy(session);
    net_link_destroy(link);
    coop_world_close(&world);
}

/* A side sends a heartbeat at least every COOP_HEARTBEAT_S whatever its own timeout and idle
   ticks, so a peer with the shortest timeout allowed hears it; a shorter timeout is refused. */
static void test_heartbeats_come_whatever_the_senders_timeout(void) {
    coop_world_open(&world, 18, 1, NULL);
    net_link_t *link = net_link_sim_host(world.sim, 1, 1);
    coop_session_config_t config = {.link = link, .seats = 2, .tick_hz = 60, .silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S - 1.0F};
    TEST_ASSERT_NOT_NULL(coop_session_config_error(&config, true));
    config.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    TEST_ASSERT_NULL(coop_session_config_error(&config, true));
    net_link_destroy(link);
    coop_world_close(&world);

    coop_world_open(&world, 19, 1, NULL);
    coop_side_config_t host = host_side();
    host.tick_hz = 1;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_join(&world, 0, &guest);
    world.dt = 1.0;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_session_set_idle_ticks(world.host, COOP_IDLE_TICKS_MAX);
    coop_session_set_idle_ticks(world.guest[0], COOP_IDLE_TICKS_MAX);
    coop_world_run(&world, 60.0);
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    coop_world_close(&world);
}

/* After this side's own pause its silence clock starts over: the first poll back, before a
   fresh heartbeat could cross, is no peer's silence. */
static void test_a_sides_own_pause_restarts_its_silence_clock(void) {
    net_link_sim_config_t config = {0};
    coop_world_open(&world, 20, 2, &config);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 60.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    net_link_conditions_t clean = {0}, lost = {.loss = 1.0F}, late = {.delay_ms = 100.0F};
    coop_world_conditions(&world, 0, &clean, &lost);
    coop_world_run(&world, 0.1); /* the guest takes what was already on its way */
    world.frozen = 1U;
    coop_world_run(&world, 2.0 * (double)COOP_SILENCE_TIMEOUT_MIN_S);
    coop_world_conditions(&world, 0, &late, &late);
    world.frozen = 0;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    coop_world_close(&world);
}

/* A link whose reliable queue holds fewer than three largest messages is refused: a baseline
   piece and a record beside it could not both fit, and FULL closes the guest. */
static void test_a_link_too_small_for_three_largest_messages_is_refused(void) {
    net_link_sim_config_t small = {.max_reliable_bytes = 16384, .reliable_queue_bytes = 32768};
    coop_world_open(&world, 21, 1, &small);
    net_link_t *link = net_link_sim_host(world.sim, 1, 1);
    coop_session_config_t config = {.link = link, .seats = 2, .tick_hz = 60};
    TEST_ASSERT_NOT_NULL(coop_session_config_error(&config, true));
    TEST_ASSERT_NULL(coop_session_host(&config));
    net_link_destroy(link);
    coop_world_close(&world);
}

/* A reading guest on a slow path with records queued keeps acknowledging the host's state
   packets as they come through; a deaf one that still sends acknowledges nothing new and is
   closed STALLED, and so is one whose transport took everything but whose game never read it. */
static void test_stalled_follows_what_the_guests_game_acknowledged(void) {
    net_link_sim_config_t config = {0};
    coop_world_open(&world, 22, 2, &config);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    /* Room for the state packets and a little more: the records crawl behind them. */
    net_link_conditions_t slow = {.delay_ms = 10.0F, .rate_bytes_per_s = 4000}, back = {.delay_ms = 10.0F};
    coop_world_conditions(&world, 0, &back, &slow);
    world.on_tick = send_state;
    static uint8_t record[1000];
    for (int round = 0; round < 6; round++) {
        for (int i = 0; i < 3; i++) {
            TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, sizeof(record)));
        }
        coop_world_run(&world, 4.0);
    }
    TEST_ASSERT_NULL(host_left(1));
    coop_world_close(&world);

    for (int swallow = 0; swallow < 2; swallow++) {
        coop_world_open(&world, 23U + (uint32_t)swallow, 2, &config);
        coop_world_host(&world, &host);
        coop_world_join(&world, 0, &guest);
        coop_world_run(&world, 1.0);
        coop_log_clear(&world.host_log);
        world.deaf = 1U;
        world.swallow = swallow ? 1U : 0U;
        for (int t = 0; t < 4; t++) {
            TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, 100));
            coop_world_run(&world, 1.0);
        }
        coop_world_run(&world, 2.0 * (double)COOP_SILENCE_TIMEOUT_MIN_S);
        const coop_logged_t *left = host_left(1);
        TEST_ASSERT_NOT_NULL_MESSAGE(left, swallow ? "a swallowing guest was not closed" : "a deaf guest was not closed");
        TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_STALLED, left->event.reason);
        TEST_ASSERT_TRUE(left->event.kept);
        coop_world_close(&world);
    }
}

/* Frames of half a second with 16 idle ticks: the heartbeat follows the clock, not the ticks. */
static void test_heartbeats_follow_the_clock_through_slow_frames(void) {
    coop_world_open(&world, 24, 1, NULL);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_session_set_idle_ticks(world.host, COOP_IDLE_TICKS_MAX);
    coop_session_set_idle_ticks(world.guest[0], COOP_IDLE_TICKS_MAX);
    world.dt = 0.5;
    coop_world_run(&world, 30.0);
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    coop_world_close(&world);
}

/* Ten state packets a tick over a half-second round trip: every acknowledgement names a packet
   older than the fate window, yet each one is newer than the last, so the guest is reading. */
static uint32_t burst_per_tick;
static void send_burst(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[8] = {1};
    coop_session_t *session = side == COOP_WORLD_HOST ? w->host : w->guest[side];
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        if (coop_session_seated(session, seat) && seat != coop_session_seat(session)) {
            for (uint32_t i = 0; i < (side == COOP_WORLD_HOST ? burst_per_tick : 1U); i++) {
                (void)coop_session_send_state(session, seat, payload, sizeof(payload), NULL);
            }
        }
    }
}

static void test_acknowledgements_past_the_fate_window_still_count(void) {
    net_link_sim_config_t roomy = {.queue_messages = 8192, .unreliable_queue_bytes = 1U << 20};
    coop_world_open(&world, 30, 2, &roomy);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    net_link_conditions_t far = {.delay_ms = 250.0F};
    coop_world_conditions(&world, 0, &far, &far);
    coop_world_run(&world, 2.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    burst_per_tick = 10;
    world.on_tick = send_burst;
    coop_world_run(&world, (double)COOP_SILENCE_TIMEOUT_DEFAULT_S + 10.0);
    TEST_ASSERT_NULL(host_left(1));
    coop_world_close(&world);
}

/* 2048 one-byte records take every message slot of the link; a baseline then waits for its cut
   in the session's outbox instead of closing the guest, and arrives once the guest reads. */
static void test_a_cut_the_link_cannot_take_waits_in_the_outbox(void) {
    world_with(31, 0, 0, 10.0F);
    static const uint8_t one[1] = {7};
    for (int i = 0; i < 2048; i++) {
        (void)coop_session_send_record(world.host, 1, one, 1);
    }
    static const uint8_t base[1] = {9};
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, base, 1));
    TEST_ASSERT_EQUAL_UINT8(1, world.host->seat[1].outbox_count); /* the cut waits */
    coop_world_run(&world, 2.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    /* The guest's log keeps only its first events, the records: the host shows the rest left. */
    TEST_ASSERT_EQUAL_UINT8(0, world.host->seat[1].outbox_count);
    TEST_ASSERT_FALSE(world.host->seat[1].baseline_busy);
    TEST_ASSERT_TRUE(world.guest_log[0].count > COOP_WORLD_LOG);
    coop_world_close(&world);
}

/* A deaf guest whose link takes nothing while players keep coming and going: its outbox fills,
   and only then is it closed STALLED. */
static void test_a_deaf_guests_full_outbox_closes_it(void) {
    net_link_sim_config_t tight = {.queue_messages = 4};
    coop_world_open(&world, 33, 3, &tight);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t a = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &a);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    world.deaf = 1U;
    uint32_t churns = 0;
    for (; churns < COOP_OUTBOX_MAX && !host_left(1); churns++) {
        coop_side_config_t b = guest_side(OTHER_ID);
        coop_world_join(&world, 1, &b);
        coop_world_run(&world, 0.2);
        coop_world_drop(&world, 1);
        coop_world_run(&world, 0.2);
    }
    const coop_logged_t *left = host_left(1);
    TEST_ASSERT_NOT_NULL(left);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_STALLED, left->event.reason);
    TEST_ASSERT_TRUE(churns >= (COOP_OUTBOX_MAX - 4U) / 2U);
    coop_world_close(&world);
}

/* A guest frozen for 30 s while its link's slots fill with the host's state and other players
   come and go: the notices wait in the outbox and reach it after the freeze; nobody is closed. */
static void test_notices_during_a_freeze_wait_in_the_outbox(void) {
    net_link_sim_config_t config = {0};
    coop_world_open(&world, 32, 3, &config);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t a = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &a);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    burst_per_tick = 2;
    world.on_tick = send_burst;
    world.frozen = 1U;
    coop_world_run(&world, 20.0);
    coop_side_config_t b = guest_side(OTHER_ID);
    coop_world_join(&world, 1, &b);
    coop_world_run(&world, 3.0);
    coop_world_drop(&world, 1);
    coop_world_run(&world, 7.0);
    coop_log_clear(&world.guest_log[0]);
    world.frozen = 0;
    coop_world_run(&world, 2.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    /* The guest's log fills with the host's state packets; the outbox shows the notices left. */
    TEST_ASSERT_EQUAL_UINT8(0, world.host->seat[1].outbox_count);
    TEST_ASSERT_FALSE(coop_session_seated(world.guest[0], 2));
    coop_world_close(&world);
}

/* The host's numbers run a whole 16-bit turn ahead of the last acknowledgement in one burst,
   then slow to heartbeats behind a narrow path: the guest's acknowledgements of the burst's
   packets still advance, and it is not closed. */
static void test_acknowledgements_after_a_large_burst_still_count(void) {
    net_link_sim_config_t config = {0};
    coop_world_open(&world, 40, 2, &config);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    net_link_conditions_t narrow = {.delay_ms = 10.0F, .rate_bytes_per_s = 1000}, back = {.delay_ms = 10.0F};
    coop_world_conditions(&world, 0, &back, &narrow);
    coop_session_set_idle_ticks(world.host, COOP_IDLE_TICKS_MAX); /* the rate drops to heartbeats */
    coop_world_step(&world);
    const uint32_t burst = 65541U; /* more than a 16-bit turn of numbers */
    static const uint8_t payload[8] = {3};
    for (uint32_t i = 0; i < burst; i++) {
        (void)coop_session_send_state(world.host, 1, payload, sizeof(payload), NULL);
    }
    coop_world_run(&world, (double)COOP_SILENCE_TIMEOUT_DEFAULT_S + 15.0);
    TEST_ASSERT_NULL(host_left(1));
    coop_world_close(&world);
}

/* A link that refuses the guest's hello a few times: the hello goes again each tick and the
   guest is seated, inside the handshake deadline. */
typedef struct refusing_link {
    net_link_t base;
    net_link_t *inner;
    uint32_t refusals;
} refusing_link_t;
static net_link_send_result_t refusing_send(net_link_t *link, net_link_peer_t peer, uint8_t lane, uint32_t flags, const void *data, uint32_t size) {
    refusing_link_t *r = (refusing_link_t *)link;
    if ((flags & NET_LINK_SEND_RELIABLE) && r->refusals > 0) {
        r->refusals--;
        return NET_LINK_SEND_FULL;
    }
    return net_link_send(r->inner, peer, lane, flags, data, size);
}
static uint32_t refusing_poll(net_link_t *link, net_link_event_t *events, uint32_t capacity) { return net_link_poll(((refusing_link_t *)link)->inner, events, capacity); }
static void refusing_flush(net_link_t *link) { net_link_flush(((refusing_link_t *)link)->inner); }
static void refusing_close(net_link_t *link, net_link_peer_t peer, uint32_t reason) { net_link_close(((refusing_link_t *)link)->inner, peer, reason); }
static void refusing_destroy(net_link_t *link) { net_link_destroy(((refusing_link_t *)link)->inner); }
static bool refusing_stats(const net_link_t *link, net_link_peer_t peer, net_link_stats_t *out) { return net_link_stats(((const refusing_link_t *)link)->inner, peer, out); }
static uint64_t refusing_identity(const net_link_t *link, net_link_peer_t peer) { return net_link_identity(((const refusing_link_t *)link)->inner, peer); }
static const net_link_ops_t REFUSING_OPS = {refusing_send, refusing_poll, refusing_flush, refusing_close, refusing_destroy, refusing_stats, refusing_identity, NULL, NULL};

static void test_a_refused_hello_is_sent_again(void) {
    coop_world_open(&world, 41, 1, NULL);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    static refusing_link_t refusing;
    refusing.inner = net_link_sim_guest(world.sim, GUEST_ID);
    TEST_ASSERT_NOT_NULL(refusing.inner);
    net_link_init(&refusing.base, &REFUSING_OPS, net_link_lane_count(refusing.inner), net_link_max_unreliable(refusing.inner), net_link_max_reliable(refusing.inner));
    refusing.base.reliable_capacity = net_link_reliable_capacity(refusing.inner);
    refusing.refusals = 3;
    world.guest_link[0] = &refusing.base;
    coop_session_config_t config = {.link = &refusing.base, .build_key = BUILD, .player_key = 1};
    world.guest[0] = coop_session_join(&config);
    TEST_ASSERT_NOT_NULL(world.guest[0]);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_world_close(&world);
}


/* A link that watches what a session sends: sends to no peer, the size of the last state packet
   and how many it took. It can refuse every send, every reliable one, or unreliable ones past a
   size (a link with only that much of its budget left). */
typedef struct watching_link {
    net_link_t base;
    net_link_t *inner;
    uint32_t to_nobody;
    uint32_t last_unreliable;
    uint32_t unreliable_taken;
    uint32_t unreliable_max; /* zero: no limit */
    uint32_t reliable_every; /* nonzero: one reliable send in this many is taken */
    uint32_t reliable_tries;
    bool refuse;
} watching_link_t;
static net_link_send_result_t watching_send(net_link_t *link, net_link_peer_t peer, uint8_t lane, uint32_t flags, const void *data, uint32_t size) {
    watching_link_t *w = (watching_link_t *)link;
    w->to_nobody += peer == NET_LINK_PEER_NONE ? 1U : 0U;
    const bool reliable = (flags & NET_LINK_SEND_RELIABLE) != 0;
    const bool reliable_refused = reliable && w->reliable_every != 0 && ++w->reliable_tries % w->reliable_every != 0;
    if (w->refuse || reliable_refused || (!reliable && w->unreliable_max != 0 && size > w->unreliable_max)) {
        return reliable ? NET_LINK_SEND_FULL : NET_LINK_SEND_DROPPED;
    }
    if (!reliable) {
        w->last_unreliable = size;
        w->unreliable_taken++;
    }
    return net_link_send(w->inner, peer, lane, flags, data, size);
}
static uint32_t watching_poll(net_link_t *link, net_link_event_t *events, uint32_t capacity) { return net_link_poll(((watching_link_t *)link)->inner, events, capacity); }
static void watching_flush(net_link_t *link) { net_link_flush(((watching_link_t *)link)->inner); }
static void watching_close(net_link_t *link, net_link_peer_t peer, uint32_t reason) { net_link_close(((watching_link_t *)link)->inner, peer, reason); }
static void watching_destroy(net_link_t *link) { (void)link; } /* the world destroys the inner link */
static bool watching_stats(const net_link_t *link, net_link_peer_t peer, net_link_stats_t *out) { return net_link_stats(((const watching_link_t *)link)->inner, peer, out); }
static uint64_t watching_identity(const net_link_t *link, net_link_peer_t peer) { return net_link_identity(((const watching_link_t *)link)->inner, peer); }
static const net_link_ops_t WATCHING_OPS = {watching_send, watching_poll, watching_flush, watching_close, watching_destroy, watching_stats, watching_identity, NULL, NULL};

/* Puts a watching link between `session` and its link. */
static void watch(watching_link_t *w, coop_session_t *session) {
    memset(w, 0, sizeof(*w));
    w->inner = session->link;
    net_link_init(&w->base, &WATCHING_OPS, net_link_lane_count(w->inner), net_link_max_unreliable(w->inner), net_link_max_reliable(w->inner));
    w->base.reliable_capacity = net_link_reliable_capacity(w->inner);
    session->link = &w->base;
}

/* The host's own seat and a guest's view of the other guests are seated but have no path: a
   heartbeat, overdue or not, never goes to no peer. */
static void test_no_heartbeat_goes_to_a_seat_without_a_path(void) {
    coop_world_open(&world, 61, 2, NULL);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t a = guest_side(GUEST_ID), b = guest_side(OTHER_ID);
    coop_world_join(&world, 0, &a);
    coop_world_join(&world, 1, &b);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_TRUE(coop_session_seated(world.guest[0], 2) || coop_session_seated(world.guest[0], 1));
    static watching_link_t host_watch, guest_watch;
    watch(&host_watch, world.host);
    watch(&guest_watch, world.guest[0]);
    world.on_tick = send_state;
    coop_world_run(&world, 5.0);
    world.on_tick = NULL;
    coop_world_run(&world, 5.0); /* heartbeats alone */
    TEST_ASSERT_EQUAL_UINT32(0, host_watch.to_nobody);
    TEST_ASSERT_EQUAL_UINT32(0, guest_watch.to_nobody);
    TEST_ASSERT_TRUE(host_watch.last_unreliable > 0 && guest_watch.last_unreliable > 0);
    coop_world_close(&world);
}

/* The host's game sends a state and a record to every seated guest every tick. */
static void state_and_record(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[8] = {1};
    if (side == COOP_WORLD_HOST) {
        for (uint8_t seat = 1; seat < COOP_SEATS_MAX; seat++) {
            if (coop_session_seated(w->host, seat)) {
                (void)coop_session_send_state(w->host, seat, payload, sizeof(payload), NULL);
                (void)coop_session_send_record(w->host, seat, payload, sizeof(payload));
            }
        }
    }
}

/* A path overdue for a state packet while a record waits for its turn: the game's own state
   takes the overdue turn, not an empty heartbeat the session sends ahead of it. */
static void test_an_overdue_path_takes_the_games_state(void) {
    seat_one(62, NULL);
    static watching_link_t host_watch;
    watch(&host_watch, world.host);
    world.on_tick = state_and_record;
    host_watch.refuse = true;
    coop_world_run(&world, 2.5 * (double)COOP_HEARTBEAT_S);
    world.on_tick = NULL;
    host_watch.refuse = false;
    host_watch.last_unreliable = 0;
    coop_session_set_time(world.host, world.host->now_s + world.dt);
    TEST_ASSERT_TRUE(world.host->now_s - world.host->seat[1].state_sent_s >= 2.0 * (double)COOP_HEARTBEAT_S);
    static const uint8_t payload[32] = {7};
    uint32_t number = 0;
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_state(world.host, 1, payload, sizeof(payload), &number));
    TEST_ASSERT_TRUE(host_watch.last_unreliable >= sizeof(payload));
    coop_world_close(&world);
}

/* Two paths overdue, a record waiting on each: the game's state to the first guest sends no empty
   heartbeat to the second, whose own state then still takes its overdue turn. */
static void test_each_overdue_path_takes_the_games_state(void) {
    coop_world_open(&world, 63, 2, NULL);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t a = guest_side(GUEST_ID), b = guest_side(OTHER_ID);
    coop_world_join(&world, 0, &a);
    coop_world_join(&world, 1, &b);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1) && coop_session_seated(world.host, 2));
    static watching_link_t host_watch;
    watch(&host_watch, world.host);
    world.on_tick = state_and_record;
    host_watch.refuse = true;
    coop_world_run(&world, 2.5 * (double)COOP_HEARTBEAT_S);
    world.on_tick = NULL;
    host_watch.refuse = false;
    coop_session_set_time(world.host, world.host->now_s + world.dt);
    static const uint8_t payload[32] = {7};
    for (uint8_t seat = 1; seat <= 2; seat++) {
        TEST_ASSERT_TRUE(world.host->now_s - world.host->seat[seat].state_sent_s >= 2.0 * (double)COOP_HEARTBEAT_S);
    }
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_state(world.host, 1, payload, sizeof(payload), NULL));
    TEST_ASSERT_EQUAL_UINT32(1, host_watch.unreliable_taken);
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_state(world.host, 2, payload, sizeof(payload), NULL));
    TEST_ASSERT_EQUAL_UINT32(2, host_watch.unreliable_taken);
    TEST_ASSERT_TRUE(host_watch.last_unreliable >= sizeof(payload));
    coop_world_close(&world);
}

/* The host's game sends a large state to guest 0 every tick. */
static void large_state(void *context, coop_world_t *w, int side) {
    (void)context;
    static uint8_t payload[1000];
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1)) {
        (void)coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL);
    }
}

/* The link has room for an empty state packet but not for the game's large one, and notices
   wait in the outbox that the link takes one in many: on the overdue turn the refused state
   leaves the turn to the empty heartbeat, so the path still carries one every two heartbeats and
   its acknowledgements keep the guest from reading as stalled. */
static void test_a_refused_state_on_the_overdue_turn_leaves_the_heartbeat(void) {
    coop_world_open(&world, 64, 2, NULL);
    coop_side_config_t host = host_side();
    host.keep_seats = false; /* each newcomer takes seat 2 again */
    host.silence_timeout_s = 5.0F; /* the shortest a game would set: the window below outlasts it */
    coop_world_host(&world, &host);
    coop_side_config_t a = guest_side(GUEST_ID);
    a.silence_timeout_s = 5.0F;
    coop_world_join(&world, 0, &a);
    coop_world_run(&world, 0.5);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    TEST_ASSERT_TRUE(coop_session_state_max(world.host) >= 1000);
    static watching_link_t host_watch;
    watch(&host_watch, world.host);
    host_watch.unreliable_max = 200;
    host_watch.reliable_every = 240; /* notices drain over seconds, as on a link with no spare slot */
    world.on_tick = large_state;
    for (int cycle = 0; cycle < 5; cycle++) { /* a JOINED and a LEFT notice for guest 0 each */
        coop_side_config_t b = guest_side(OTHER_ID + (uint64_t)cycle);
        coop_world_join(&world, 1, &b);
        coop_world_run(&world, 0.3);
        TEST_ASSERT_TRUE(coop_session_seated(world.host, 2));
        coop_world_drop(&world, 1);
        coop_world_run(&world, 0.3);
    }
    TEST_ASSERT_TRUE(world.host->seat[1].outbox_count >= 4);
    const uint32_t before = host_watch.unreliable_taken;
    const double window = 8.0 * (double)COOP_HEARTBEAT_S;
    coop_world_run(&world, window);
    TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed the guest");
    TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "the guest was closed");
    /* at least one empty state packet every two heartbeats */
    TEST_ASSERT_TRUE(host_watch.unreliable_taken - before >= (uint32_t)(window / (2.0 * (double)COOP_HEARTBEAT_S)) - 1U);
    coop_world_close(&world);
}

/* A state send held back by the outbox transmits nothing, so it takes no number: the caller's is
   left as it was and the next transmitted packet follows the last one by one. */
static void test_a_state_held_back_by_the_outbox_takes_no_number(void) {
    net_link_sim_config_t tiny = {.queue_messages = 2}; /* a heartbeat and one more */
    coop_world_open(&world, 51, 2, &tiny);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    world.frozen = 1U;
    coop_side_config_t other = guest_side(OTHER_ID);
    coop_world_join(&world, 1, &other); /* its JOINED notice waits for guest 0's slots */
    coop_world_run(&world, 0.3);
    TEST_ASSERT_TRUE(world.host->seat[1].outbox_count > 0);
    static const uint8_t payload[4] = {1};
    const uint32_t next = world.host->seat[1].send.next;
    uint32_t number = 0xBEEF;
    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_EQUAL(COOP_SEND_DROPPED, coop_session_send_state(world.host, 1, payload, sizeof(payload), &number));
    }
    TEST_ASSERT_EQUAL_UINT32(0xBEEF, number);
    TEST_ASSERT_EQUAL_UINT32(next, world.host->seat[1].send.next);
    coop_world_close(&world);
}

/* A reordered packet from before a large burst carries an acknowledgement one behind the last:
   it is no progress and must not jump a wrap ahead, so the genuine acknowledgements that follow
   keep counting. */
static void test_a_reordered_acknowledgement_moves_nothing(void) {
    seat_one(60, NULL);
    world.on_tick = NULL;
    coop_seat_t *path = &world.host->seat[1];
    path->state_credit = 1.0e9;
    coop_wire_msg_t msg = {.kind = COOP_WIRE_STATE, .number = 40000, .tick = path->recv.newest_tick + 1000U, .has_ack = true};
    msg.ack = path->send.next - 1U;
    coop_seat_take_state(world.host, path, &msg, 1); /* a fresh acknowledgement of the newest */
    const uint32_t base = path->ack_newest;
    for (uint32_t i = 0; i < 65550U; i++) {
        coop_send_window_push(&path->send, world.host->now_s);
    }
    coop_wire_msg_t late = msg;
    late.number = msg.number - 5U; /* reordered: older than what came from the guest */
    late.ack = base - 1U;
    coop_seat_take_state(world.host, path, &late, 1);
    TEST_ASSERT_EQUAL_UINT32(base, path->ack_newest);
    for (uint32_t k = 1; k < 40; k++) {
        world.host->now_s += 1.0;
        msg.number++;
        msg.tick++;
        msg.ack = base + k;
        coop_seat_take_state(world.host, path, &msg, 1);
        TEST_ASSERT_TRUE_MESSAGE(path->acked_s == world.host->now_s, "a genuine acknowledgement did not count");
    }
    coop_world_close(&world);
}

/* Half a wrap of state sends dropped behind the outbox, then the guest reads again: the
   packets that follow continue its acknowledgements and it is never closed STALLED. */
static void test_a_long_run_of_local_drops_leaves_the_acknowledgements_whole(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 61, 2, &tiny);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    world.frozen = 1U;
    coop_side_config_t other = guest_side(OTHER_ID);
    coop_world_join(&world, 1, &other);
    coop_world_run(&world, 0.3);
    TEST_ASSERT_TRUE(world.host->seat[1].outbox_count > 0);
    static const uint8_t payload[4] = {1};
    for (uint32_t i = 0; i < 40000U; i++) {
        (void)coop_session_send_state(world.host, 1, payload, sizeof(payload), NULL);
    }
    world.frozen = 0;
    coop_world_run(&world, 3.0 * (double)COOP_SILENCE_TIMEOUT_MIN_S);
    TEST_ASSERT_NULL(host_left(1));
    coop_world_close(&world);
}

/* A stale guest packet, older by the guest's own number than one already taken, carries an old
   acknowledgement: it marks no packet of the host's ARRIVED. */
static void test_a_stale_packet_marks_no_fate(void) {
    seat_one(64, NULL);
    world.on_tick = NULL;
    coop_seat_t *path = &world.host->seat[1];
    path->state_credit = 1.0e9;
    static const uint8_t payload[4] = {1};
    uint32_t pending = 0;
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_state(world.host, 1, payload, sizeof(payload), &pending));
    TEST_ASSERT_EQUAL(COOP_PACKET_PENDING, coop_session_packet_fate(world.host, 1, pending));
    coop_wire_msg_t stale = {.kind = COOP_WIRE_STATE, .number = path->recv.newest - 3U, .tick = 1, .has_ack = true, .ack = pending};
    coop_seat_take_state(world.host, path, &stale, 1);
    TEST_ASSERT_EQUAL(COOP_PACKET_PENDING, coop_session_packet_fate(world.host, 1, pending));
    coop_world_close(&world);
}

/* One message slot, a guest that polls every tick, a baseline and a record every tenth tick:
   the heartbeats leave room, the baseline completes and the records arrive. */
static uint32_t record_ticks;
static void record_now_and_then(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[8] = {5};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1) && ++record_ticks % 10U == 0U) {
        (void)coop_session_send_record(w->host, 1, record, sizeof(record));
    }
}

static void test_one_message_slot_leaves_room_for_baselines_and_records(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1, .max_reliable_bytes = 2048, .reliable_queue_bytes = 8192};
    coop_world_open(&world, 62, 2, &tiny);
    coop_side_config_t host = host_side();
    host.baseline_max = 1U << 15;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = 1U << 15;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    static uint8_t baseline[20000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    record_ticks = 0;
    world.on_tick = record_now_and_then;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NOT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE), "the baseline never completed");
    TEST_ASSERT_TRUE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) >= 10);
    coop_world_close(&world);
}

static void state_every_tick_then_a_record(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t state[32] = {7};
    static const uint8_t record[8] = {5};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1)) {
        (void)coop_session_send_state(w->host, 1, state, sizeof(state), NULL);
        if (++record_ticks % 10U == 0U) {
            (void)coop_session_send_record(w->host, 1, record, sizeof(record));
        }
    }
}

static void test_state_sent_ahead_of_records_leaves_them_a_message_slot(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 63, 2, &tiny);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    record_ticks = 0;
    world.on_tick = state_every_tick_then_a_record;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) >= 10, "state every tick starved the records");
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_STATE) > 0, "the state never went");
    coop_world_close(&world);
}

/* The game drains its records until the link refuses one, every tick, and sends state: the
   refused records hold the state back, yet a heartbeat still goes each second and the reading
   guest is never closed STALLED. */
static void drain_records_and_state(void *context, coop_world_t *w, int side) {
    (void)context;
    static uint8_t record[16000];
    static const uint8_t payload[8] = {2};
    if (side != COOP_WORLD_HOST || !coop_session_seated(w->host, 1)) {
        return;
    }
    (void)coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL);
    for (int i = 0; i < 8 && coop_session_send_record(w->host, 1, record, sizeof(record)) == COOP_SEND_OK; i++) {
    }
}

static void test_refused_records_every_tick_leave_the_heartbeat(void) {
    net_link_sim_config_t config = {.reliable_queue_bytes = 3U * 16384U, .max_reliable_bytes = 16384};
    coop_world_open(&world, 70, 2, &config);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    net_link_conditions_t path = {.delay_ms = 30.0F};
    coop_world_conditions(&world, 0, &path, &path);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    world.on_tick = drain_records_and_state;
    coop_world_run(&world, 4.0 * (double)COOP_SILENCE_TIMEOUT_MIN_S);
    TEST_ASSERT_NULL(host_left(1));
    coop_world_close(&world);
}

/* A baseline of a mebibyte over one message slot and 2 KB pieces takes many seconds: a heartbeat
   still gets a slot each second, so the guest is not closed and gets the baseline. */
static void test_a_long_baseline_leaves_the_heartbeat(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1, .max_reliable_bytes = 2048, .reliable_queue_bytes = 8192};
    coop_world_open(&world, 71, 2, &tiny);
    coop_side_config_t host = host_side();
    host.seats = 2;
    host.baseline_max = 1U << 20;
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = 1U << 20;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    static uint8_t baseline[1U << 20];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    coop_world_run(&world, 20.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NOT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE), "the baseline never completed");
    coop_world_close(&world);
}

/* State every tick and a baseline over one message slot: the two take turns and the baseline
   completes. */
static void state_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[8] = {4};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1)) {
        (void)coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL);
    }
}

static void test_state_every_tick_leaves_room_for_a_baseline(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1, .max_reliable_bytes = 2048, .reliable_queue_bytes = 8192};
    coop_world_open(&world, 72, 2, &tiny);
    coop_side_config_t host = host_side();
    host.baseline_max = 1U << 15;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = 1U << 15;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    static uint8_t baseline[20000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    world.on_tick = state_every_tick;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NOT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE), "state every tick starved the baseline");
    coop_world_close(&world);
}

/* One message slot and a record attempted every tick: a heartbeat that is due takes the slot
   before the next record, so the reading guest keeps acknowledging and records keep arriving. */
static void record_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[8] = {6};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1)) {
        (void)coop_session_send_record(w->host, 1, record, sizeof(record));
    }
}

static void test_a_due_heartbeat_goes_before_records(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 80, 2, &tiny);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    coop_log_clear(&world.guest_log[0]);
    world.on_tick = record_every_tick;
    coop_world_run(&world, 3.0 * (double)COOP_SILENCE_TIMEOUT_MIN_S);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) >= 100);
    coop_world_close(&world);
}

/* A delayed duplicate whose number reads half a range newer but whose tick is old: the receive
   window rejects it, and so it changes no fate and no acknowledgement progress. */
static void test_a_duplicate_with_an_old_tick_acknowledges_nothing(void) {
    seat_one(81, NULL);
    world.on_tick = NULL;
    coop_seat_t *path = &world.host->seat[1];
    path->state_credit = 1.0e9;
    static const uint8_t payload[4] = {1};
    uint32_t pending = 0;
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_state(world.host, 1, payload, sizeof(payload), &pending));
    const uint32_t old_tick = path->recv.newest_tick;
    coop_wire_msg_t newer = {.kind = COOP_WIRE_STATE, .number = 40000, .tick = old_tick + 1000U};
    coop_seat_take_state(world.host, path, &newer, 1);
    const double acked = path->acked_s;
    world.host->now_s += 1.0;
    coop_wire_msg_t stale = {.kind = COOP_WIRE_STATE, .number = 1, .tick = old_tick, .has_ack = true, .ack = pending};
    coop_seat_take_state(world.host, path, &stale, 1);
    TEST_ASSERT_EQUAL(COOP_PACKET_PENDING, coop_session_packet_fate(world.host, 1, pending));
    TEST_ASSERT_TRUE(path->acked_s == acked);
    coop_world_close(&world);
}

/* A guest frozen for 21 s while the host sends 40,000 small states, up to 33 a tick: its first
   acknowledgement after it resumes jumps that far ahead, and it counts. */
static void burst_33(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[2] = {7};
    static uint32_t total;
    if (side != COOP_WORLD_HOST || !coop_session_seated(w->host, 1)) {
        return;
    }
    for (uint32_t i = 0; i < 33 && total < 40000U; i++, total++) {
        (void)coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL);
    }
}

static void test_a_long_unacknowledged_burst_stays_inside_the_window(void) {
    net_link_sim_config_t roomy = {.queue_messages = 65536, .unreliable_queue_bytes = 1U << 22};
    coop_world_open(&world, 82, 2, &roomy);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    world.frozen = 1U;
    world.on_tick = burst_33;
    coop_world_run(&world, 21.0);
    world.frozen = 0;
    coop_world_run(&world, 40.0);
    TEST_ASSERT_NULL(host_left(1));
    coop_world_close(&world);
}

/* Ten seconds of the host's packets lost toward the guest while it sends 33 states a tick and the
   guest's side stays healthy: once delivery returns the guest acknowledges again and is not
   closed STALLED. */
static void states_33(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[2] = {8};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1)) {
        for (int i = 0; i < 33; i++) {
            (void)coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL);
        }
    }
}

static void test_a_long_loss_burst_recovers(void) {
    net_link_sim_config_t roomy = {.queue_messages = 8192, .unreliable_queue_bytes = 1U << 20};
    coop_world_open(&world, 90, 2, &roomy);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    world.on_tick = states_33;
    net_link_conditions_t clean = {0}, lost = {.loss = 1.0F};
    coop_world_conditions(&world, 0, &clean, &lost);
    coop_world_run(&world, 10.0);
    coop_world_conditions(&world, 0, &clean, &clean);
    coop_world_run(&world, (double)COOP_SILENCE_TIMEOUT_DEFAULT_S + 5.0);
    TEST_ASSERT_NULL(host_left(1));
    coop_seat_stats_t stats;
    TEST_ASSERT_TRUE(coop_session_seat_stats(world.host, 1, &stats));
    TEST_ASSERT_TRUE(stats.loss >= 0.0F && stats.loss < 0.5F);
    coop_world_close(&world);
}

/* One tick a second and no game state: a record retried before each end_tick goes, since the due
   heartbeat goes first in the same call and leaves the link room. */
static uint32_t record_tries;
static void record_once(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[8] = {9};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1) && record_tries < 1000U) {
        if (coop_session_send_record(w->host, 1, record, sizeof(record)) == COOP_SEND_OK) {
            record_tries = 1000U;
        } else {
            record_tries++;
        }
    }
}

static void test_a_record_goes_at_one_tick_a_second(void) {
    coop_world_open(&world, 91, 1, NULL);
    coop_side_config_t host = host_side();
    host.tick_hz = 1;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    world.dt = 1.0;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    record_tries = 0;
    world.on_tick = record_once;
    coop_world_run(&world, 10.0);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD), "the record never went");
    coop_world_close(&world);
}

/* A guest packet held back by the network while the host sends 65,536 more and the guest
   acknowledges them in batches: delivered at last it is new to the receive window (its bit was
   missing), but older than the guest's newest, and its ack of the packet sent 65,536 before the
   host's newest must not mark that newest ARRIVED. */
#define AS_NUMBER(field, value) ((__typeof__(field))(value))
static void test_a_reordered_old_guest_packet_marks_nothing_after_65536_packets(void) {
    seat_one(92, NULL);
    world.on_tick = NULL;
    coop_seat_t *path = &world.host->seat[1];
    path->state_credit = 1.0e9;
    const uint32_t tick = path->recv.newest_tick + 100U;
    coop_wire_msg_t g = {.kind = COOP_WIRE_STATE, .tick = tick, .has_ack = true};
    for (uint32_t batch = 0; batch < 4; batch++) {
        for (uint32_t i = 0; i < 16384U; i++) {
            coop_send_window_push(&path->send, world.host->now_s);
        }
        g.number = AS_NUMBER(g.number, path->recv.newest + 2U); /* leaves a hole the late one fills */
        g.tick = tick + batch;
        g.ack = AS_NUMBER(g.ack, path->send.next - 1U);
        coop_seat_take_state(world.host, path, &g, 1);
    }
    coop_send_window_push(&path->send, world.host->now_s); /* the host's newest, pending */
    const __typeof__(path->send.next) newest = AS_NUMBER(path->send.next, path->send.next - 1U);
    TEST_ASSERT_EQUAL(COOP_PACKET_PENDING, coop_session_packet_fate(world.host, 1, newest));
    coop_wire_msg_t late = {.kind = COOP_WIRE_STATE, .tick = tick - 50U, .has_ack = true};
    late.number = AS_NUMBER(late.number, path->recv.newest - 1U);
    late.ack = AS_NUMBER(late.ack, newest - 65536U); /* the packet sent 65,536 before the newest */
    const double acked = path->acked_s;
    world.host->now_s += 1.0;
    coop_seat_take_state(world.host, path, &late, 1);
    TEST_ASSERT_EQUAL(COOP_PACKET_PENDING, coop_session_packet_fate(world.host, 1, newest));
    TEST_ASSERT_TRUE(path->acked_s == acked);
    coop_world_close(&world);
}

/* One tick a second and one message slot, both sides reading: a record retried every tick and a
   baseline take turns with the heartbeat, so records arrive, the baseline completes and the
   guest is not closed. */
static uint32_t slow_records_sent;
static void slow_record_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[8] = {10};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1) &&
        coop_session_send_record(w->host, 1, record, sizeof(record)) == COOP_SEND_OK) {
        slow_records_sent++;
    }
}

static void test_one_slot_at_one_tick_a_second_shares_heartbeats_and_reliable_work(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 93, 1, &tiny);
    coop_side_config_t host = host_side();
    host.tick_hz = 1;
    host.baseline_max = 4096;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = 4096;
    coop_world_join(&world, 0, &guest);
    world.dt = 1.0;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    coop_log_clear(&world.guest_log[0]);
    static uint8_t baseline[3000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    slow_records_sent = 0;
    world.on_tick = slow_record_every_tick;
    coop_world_run(&world, 60.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NOT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE), "the baseline never completed");
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) >= 10, "the records starved");
    coop_world_close(&world);
}

/* A loss burst leaves two largest records waiting ten seconds for their resend, so the link's
   reliable room stays short while the game retries a third record every tick: that is
   backpressure, not a contest for a message slot, so the state still goes at least every second
   tick and the reading guest is not closed STALLED. */
static uint32_t state_gap, state_gap_max;
static void state_and_a_largest_record_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static uint8_t record[16384];
    static const uint8_t payload[8] = {3};
    if (side != COOP_WORLD_HOST || !coop_session_seated(w->host, 1)) {
        return;
    }
    if (coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL) == COOP_SEND_OK) {
        state_gap = 0;
    } else if (++state_gap > state_gap_max) {
        state_gap_max = state_gap;
    }
    (void)coop_session_send_record(w->host, 1, record, coop_session_record_max(w->host));
}

static void test_reliable_backpressure_holds_back_neither_state_nor_heartbeat(void) {
    net_link_sim_config_t config = {.reliable_queue_bytes = 49152, .max_reliable_bytes = 16384};
    coop_world_open(&world, 94, 2, &config);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    static uint8_t record[16384];
    const uint32_t largest = coop_session_record_max(world.host);
    net_link_conditions_t clean = {0}, burst = {.loss = 1.0F, .retransmit_ms = 10000.0F};
    coop_world_conditions(&world, 0, &clean, &burst);
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, largest));
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, largest));
    coop_world_conditions(&world, 0, &clean, &clean);
    state_gap = state_gap_max = 0;
    world.on_tick = state_and_a_largest_record_every_tick;
    coop_world_run(&world, 4.0 * (double)COOP_SILENCE_TIMEOUT_MIN_S);
    TEST_ASSERT_NULL_MESSAGE(host_left(1), "the reading guest was closed");
    TEST_ASSERT_TRUE_MESSAGE(state_gap_max <= 1, "the state was held back two ticks in a row");
    coop_world_close(&world);
}

/* One message slot and frames two seconds apart, longer than any wait counted in time: a record
   retried every frame still takes turns with the due heartbeat and arrives. */
static void test_a_record_goes_with_frames_two_seconds_apart(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 95, 1, &tiny);
    coop_side_config_t host = host_side();
    host.tick_hz = 1;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    world.dt = 1.0;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.guest_log[0]);
    world.dt = 2.0;
    slow_records_sent = 0;
    world.on_tick = slow_record_every_tick;
    coop_world_run(&world, 40.0);
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) >= 1, "the record never went");
    coop_world_close(&world);
}

/* One tick a second and the game's state every tick on a roomy link: a state packet is itself the
   heartbeat, so every state goes and no empty one is sent beside it. */
static uint32_t states_tried, states_sent;
static void host_state_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t payload[8] = {5};
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1)) {
        states_tried++;
        states_sent += coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL) == COOP_SEND_OK ? 1U : 0U;
    }
}

static void test_the_games_state_is_the_heartbeat_at_one_tick_a_second(void) {
    coop_world_open(&world, 96, 1, NULL);
    coop_side_config_t host = host_side();
    host.tick_hz = 1;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    world.dt = 1.0;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    const uint32_t numbered = world.host->seat[1].send.next;
    states_tried = states_sent = 0;
    world.on_tick = host_state_every_tick;
    coop_world_run(&world, 30.0);
    TEST_ASSERT_TRUE(states_tried > 0);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(states_tried, states_sent, "a state was held back for a heartbeat");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(states_sent, world.host->seat[1].send.next - numbered, "an empty heartbeat went beside the state");
    coop_world_close(&world);
}

/* Frames half a second apart at 60 ticks a second on one message slot: the state takes the slot,
   a record meets FULL and the game drops it. The claim it left is given up within a bounded
   time, so the heartbeat keeps the reading guest well inside its silence timeout. */
static double beat_gap_max;
static bool record_dropped;
static void state_and_one_dropped_record(void *context, coop_world_t *w, int side) {
    send_state(context, w, side);
    if (side != COOP_WORLD_HOST || !coop_session_seated(w->host, 1)) {
        return;
    }
    const coop_seat_t *path = &w->host->seat[1];
    const double gap = w->host->now_s - path->state_sent_s;
    beat_gap_max = gap > beat_gap_max ? gap : beat_gap_max;
    if (!record_dropped) {
        static const uint8_t record[8] = {8};
        record_dropped = coop_session_send_record(w->host, 1, record, sizeof(record)) == COOP_SEND_FULL;
    }
}

static void test_a_dropped_record_at_long_frames_holds_back_no_heartbeat(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 97, 1, &tiny);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.host_log);
    world.dt = 0.5;
    beat_gap_max = 0.0;
    record_dropped = false;
    world.on_tick = state_and_one_dropped_record;
    coop_world_run(&world, 2.0 * (double)COOP_SILENCE_TIMEOUT_DEFAULT_S);
    TEST_ASSERT_TRUE_MESSAGE(record_dropped, "the record was never refused");
    TEST_ASSERT_NULL_MESSAGE(host_left(1), "the guest was closed");
    TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "the guest timed the host out");
    TEST_ASSERT_TRUE_MESSAGE(beat_gap_max < (double)COOP_SILENCE_TIMEOUT_MIN_S, "the host went silent for a timeout");
    coop_world_close(&world);
}

/* After only packet 0, an acknowledgement of a number never sent, however it compares, is no
   progress. */
static void test_an_acknowledgement_of_a_number_never_sent_is_no_progress(void) {
    seat_one(98, NULL);
    world.on_tick = NULL;
    coop_seat_t *path = &world.host->seat[1];
    path->state_credit = 1.0e9;
    coop_send_window_reset(&path->send);
    path->ack_known = false;
    coop_send_window_push(&path->send, world.host->now_s);
    const double acked = path->acked_s;
    world.host->now_s += 1.0;
    coop_wire_msg_t g = {.kind = COOP_WIRE_STATE, .tick = path->recv.newest_tick + 1U, .has_ack = true, .ack = 0x80000001U};
    g.number = path->recv.newest + 1U;
    coop_seat_take_state(world.host, path, &g, 1);
    TEST_ASSERT_TRUE_MESSAGE(path->acked_s == acked, "a number never sent moved the acknowledgement clock");
    coop_world_close(&world);
}

/* One message slot, and the game sends a record and then its state every tick: records come
   first in each tick, yet the state takes its turn with them and goes every few ticks. */
/* Two classes take turns on a slot the peer frees only a tick after it was used. */
enum { STATE_GAP_MAX = 4 };
static uint32_t state_ticks_gap, state_ticks_gap_max;
static void record_then_state_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[8] = {11};
    static const uint8_t payload[8] = {12};
    if (side != COOP_WORLD_HOST || !coop_session_seated(w->host, 1)) {
        return;
    }
    (void)coop_session_send_record(w->host, 1, record, sizeof(record));
    if (coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL) == COOP_SEND_OK) {
        state_ticks_gap = 0;
    } else if (++state_ticks_gap > state_ticks_gap_max) {
        state_ticks_gap_max = state_ticks_gap;
    }
}

static void test_records_sent_before_state_every_tick_leave_the_state_its_turn(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 99, 1, &tiny);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.guest_log[0]);
    state_ticks_gap = state_ticks_gap_max = 0;
    world.on_tick = record_then_state_every_tick;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) > 0, "the records starved");
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(STATE_GAP_MAX, state_ticks_gap_max, "the game's state starved behind the records");
    coop_world_close(&world);
}

/* The host ticks every two seconds, the guest every frame with a five-second silence timeout, on
   one message slot: at the first tick the state goes and a record meets FULL and is dropped. The
   claim it left ends in the tick the heartbeat is decided, so the guest hears the host in time. */
static void state_then_one_dropped_record(void *context, coop_world_t *w, int side) {
    send_state(context, w, side);
    if (side == COOP_WORLD_HOST && coop_session_seated(w->host, 1) && !record_dropped) {
        static const uint8_t record[8] = {13};
        record_dropped = coop_session_send_record(w->host, 1, record, sizeof(record)) == COOP_SEND_FULL;
    }
}

static void test_a_claim_left_at_two_second_host_ticks_ends_before_the_guest_times_out(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 100, 1, &tiny);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = COOP_SILENCE_TIMEOUT_MIN_S;
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    coop_log_clear(&world.guest_log[0]);
    record_dropped = false;
    world.on_tick = state_then_one_dropped_record;
    coop_session_t *host_session = world.host;
    const int frames_per_host_tick = (int)(2.0 / world.dt + 0.5);
    for (int frame = 0; frame < 6 * frames_per_host_tick; frame++) {
        world.host = frame % frames_per_host_tick == 0 ? host_session : NULL;
        coop_world_step(&world);
    }
    world.host = host_session;
    TEST_ASSERT_TRUE_MESSAGE(record_dropped, "the record was never refused");
    TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "the guest timed the host out");
    coop_world_close(&world);
}

/* One message slot that the guest frees 30 ms after each packet, 60 ticks a second, and the game
   sends its state and then retries a record every tick: the slot is often still busy when a
   class's turn comes, yet records keep going at least once a heartbeat. */
static uint32_t record_gap, record_gap_max;
static void state_then_record_every_tick(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[8] = {14};
    static const uint8_t payload[8] = {15};
    if (side != COOP_WORLD_HOST || !coop_session_seated(w->host, 1)) {
        return;
    }
    (void)coop_session_send_state(w->host, 1, payload, sizeof(payload), NULL);
    if (coop_session_send_record(w->host, 1, record, sizeof(record)) == COOP_SEND_OK) {
        record_gap = 0;
    } else if (++record_gap > record_gap_max) {
        record_gap_max = record_gap;
    }
}

static void open_slow_slot(uint64_t seed, uint32_t baseline_max) {
    net_link_sim_config_t tiny = {.queue_messages = 1, .max_reliable_bytes = 2048, .reliable_queue_bytes = 8192};
    coop_world_open(&world, seed, 1, &tiny);
    coop_side_config_t host = host_side();
    host.baseline_max = baseline_max;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = baseline_max;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    net_link_conditions_t clean = {0}, slow = {.delay_ms = 30.0F};
    coop_world_conditions(&world, 0, &clean, &slow);
    coop_log_clear(&world.guest_log[0]);
}

static void test_records_behind_state_go_while_the_slot_drains_slowly(void) {
    open_slow_slot(101, 0);
    record_gap = record_gap_max = 0;
    world.on_tick = state_then_record_every_tick;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) > 0, "no record went");
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE((uint32_t)((double)COOP_HEARTBEAT_S * 60.0), record_gap_max, "records starved behind the state");
    coop_world_close(&world);
}

static void test_a_baseline_behind_state_completes_while_the_slot_drains_slowly(void) {
    open_slow_slot(102, 1U << 15);
    static uint8_t baseline[20000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    world.on_tick = state_every_tick;
    coop_world_run(&world, 5.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE), "the baseline starved behind the state");
    coop_world_close(&world);
}

/* 100 records of 1000 bytes in one tick, right after a heartbeat, on 2000 B/s paths: 50 s or
   more on the wire, longer than the timeout. The state shares the wire with them instead of
   waiting behind them all, so nobody is closed, every record arrives and state is acknowledged
   after. */
static void burst_on_a_slow_path(uint64_t seed, bool from_host, bool from_guest) {
    net_link_sim_config_t roomy = {.queue_messages = 4096, .reliable_queue_bytes = 131072};
    seat_one(seed, &roomy);
    world.on_tick = NULL;
    net_link_conditions_t open = {0};
    net_link_conditions_t slow = {.rate_bytes_per_s = 2000};
    coop_world_conditions(&world, 0, from_guest ? &slow : &open, from_host ? &slow : &open);
    coop_seat_t *path = &world.host->seat[1];
    const coop_seat_t *beat = from_host ? path : &world.guest[0]->seat[COOP_SEAT_HOST];
    const uint32_t sent_before = beat->send.next;
    while (beat->send.next == sent_before) {
        coop_world_step(&world);
    }
    coop_log_clear(&world.host_log);
    coop_log_clear(&world.guest_log[0]);
    static const uint8_t record[1000] = {7};
    for (int i = 0; i < 100; i++) {
        if (from_host) {
            TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, sizeof(record)));
        }
        if (from_guest) {
            TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.guest[0], COOP_SEAT_HOST, record, sizeof(record)));
        }
    }
    TEST_ASSERT_TRUE(path->ack_known);
    const uint32_t acked_before = path->ack_newest;
    /* Until every record arrived, past the timeout at least: the state's share of the wire
       lengthens the burst. */
    const uint32_t to_guest = from_host ? 100U : 0U, to_host = from_guest ? 100U : 0U;
    for (int second = 0; second < 4 * (int)COOP_SILENCE_TIMEOUT_DEFAULT_S; second++) {
        coop_world_run(&world, 1.0);
        TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a guest that read every record");
        TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "the guest closed");
        if (second > (int)COOP_SILENCE_TIMEOUT_DEFAULT_S && coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) == to_guest &&
            coop_log_count(&world.host_log, COOP_EVENT_RECORD) == to_host) {
            break;
        }
    }
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 1));
    TEST_ASSERT_EQUAL_UINT32(to_guest, coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD));
    TEST_ASSERT_EQUAL_UINT32(to_host, coop_log_count(&world.host_log, COOP_EVENT_RECORD));
    TEST_ASSERT_TRUE_MESSAGE(path->ack_newest != acked_before, "no state acknowledged after the burst");
    coop_world_close(&world);
}

static void test_a_burst_longer_on_the_wire_than_the_timeout_is_no_stall(void) { burst_on_a_slow_path(102, true, false); }

static void test_a_guests_burst_longer_on_the_wire_than_the_timeout_is_no_stall(void) { burst_on_a_slow_path(103, false, true); }

static void test_bursts_both_ways_longer_on_the_wire_than_the_timeout_close_nobody(void) { burst_on_a_slow_path(104, true, true); }

/* 24 seat notices queued to a guest whose link frees its one message slot about every 260 ms, at
   a 5 s timeout: the outbox drains for over 6 s, and a heartbeat late by a heartbeat goes ahead
   of its next notice, so the reading guest is never closed and every notice still arrives. */
static void test_a_long_outbox_on_a_slow_slot_leaves_the_heartbeat(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 105, 1, &tiny);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    net_link_conditions_t clean = {0}, slow = {.delay_ms = 250.0F};
    coop_world_conditions(&world, 0, &clean, &slow);
    coop_world_run(&world, 1.0);
    coop_log_clear(&world.guest_log[0]);
    coop_seat_t *path = &world.host->seat[1];
    for (uint32_t i = 0; i < 12; i++) {
        const coop_wire_msg_t joined = {.kind = COOP_WIRE_JOINED, .seat = 2, .identity = 7000U + i};
        const coop_wire_msg_t left = {.kind = COOP_WIRE_LEFT, .seat = 2, .reason = COOP_CLOSE_LEFT};
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &joined));
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &left));
    }
    TEST_ASSERT_TRUE(path->outbox_count >= 20);
    coop_world_run(&world, 12.0);
    TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a guest behind its own outbox");
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_EQUAL_UINT32(0, path->outbox_count);
    TEST_ASSERT_EQUAL_UINT32(12, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_JOINED));
    TEST_ASSERT_EQUAL_UINT32(12, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_LEFT));
    coop_world_close(&world);
}

/* The same outbox with the game retrying a record every tick: the record holds the turn ahead of
   the state and the outbox refuses it, which is no transmission either, so it passes its turn at
   the hold limit and the late heartbeat still goes ahead of the next notice. */
static void test_a_record_retried_behind_a_long_outbox_leaves_the_heartbeat(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 106, 1, &tiny);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    net_link_conditions_t clean = {0}, slow = {.delay_ms = 250.0F};
    coop_world_conditions(&world, 0, &clean, &slow);
    coop_world_run(&world, 1.0);
    coop_log_clear(&world.guest_log[0]);
    coop_seat_t *path = &world.host->seat[1];
    for (uint32_t i = 0; i < 12; i++) {
        const coop_wire_msg_t joined = {.kind = COOP_WIRE_JOINED, .seat = 2, .identity = 7000U + i};
        const coop_wire_msg_t left = {.kind = COOP_WIRE_LEFT, .seat = 2, .reason = COOP_CLOSE_LEFT};
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &joined));
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &left));
    }
    TEST_ASSERT_TRUE(path->outbox_count >= 20);
    slow_records_sent = 0;
    world.on_tick = slow_record_every_tick;
    coop_world_run(&world, 12.0);
    TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a guest behind its own outbox and a retried record");
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_EQUAL_UINT32(0, path->outbox_count);
    TEST_ASSERT_EQUAL_UINT32(12, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_JOINED));
    TEST_ASSERT_EQUAL_UINT32(12, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_LEFT));
    TEST_ASSERT_TRUE_MESSAGE(coop_log_count(&world.guest_log[0], COOP_EVENT_RECORD) > 0, "no record went after the outbox");
    coop_world_close(&world);
}

/* A newcomer on a slow one-slot path gets the welcome and seven roster entries, with 16 seat
   notices queued behind them: the handshake leaves in about two seconds, the notices take four
   more, and past the handshake a late heartbeat goes ahead of them, so the reading newcomer is not
   closed at a 5 s timeout. */
static void test_notices_behind_a_newcomers_roster_leave_the_heartbeat(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 107, 7, &tiny);
    coop_side_config_t host = host_side();
    host.seats = 8;
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    for (int g = 0; g < 6; g++) {
        coop_side_config_t other = guest_side(GUEST_ID + 1U + (uint64_t)g);
        coop_world_join(&world, g, &other);
        coop_world_run(&world, 0.5);
    }
    coop_world_run(&world, 1.0);
    coop_side_config_t newcomer = guest_side(GUEST_ID);
    coop_world_join(&world, 6, &newcomer);
    net_link_conditions_t clean = {0}, slow = {.delay_ms = 250.0F};
    coop_world_conditions(&world, 6, &clean, &slow);
    coop_seat_t *path = &world.host->seat[7];
    for (int step = 0; step < 600 && !coop_session_seated(world.host, 7); step++) {
        coop_world_run(&world, world.dt);
    }
    TEST_ASSERT_TRUE(coop_session_seated(world.host, 7));
    TEST_ASSERT_TRUE_MESSAGE(path->outbox_count >= 6, "the roster did not wait in the outbox");
    for (uint32_t i = 0; i < 8; i++) {
        const coop_wire_msg_t joined = {.kind = COOP_WIRE_JOINED, .seat = 6, .identity = 8000U + i};
        const coop_wire_msg_t left = {.kind = COOP_WIRE_LEFT, .seat = 6, .reason = COOP_CLOSE_LEFT};
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &left));
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &joined));
    }
    coop_world_run(&world, 12.0);
    TEST_ASSERT_NULL_MESSAGE(host_left(7), "the host closed a newcomer behind the notices after its roster");
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[6], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_EQUAL_UINT32(0, path->outbox_count);
    TEST_ASSERT_EQUAL_UINT8(7, welcomed_seat(6));
    coop_world_close(&world);
}

/* The host's frames 0.3 s apart and one of them out of every 18 world steps. */
static void run_host_every(double seconds, int every) {
    static int step;
    coop_session_t *host = world.host;
    const int steps = (int)(seconds / world.dt + 0.5);
    for (int i = 0; i < steps; i++) {
        world.host = ++step % every == 0 ? host : NULL;
        coop_world_step(&world);
    }
    world.host = host;
}

/* One slot, 200 ms to the guest, host frames 0.3 s apart: 22 notices wait in the outbox, then a
   record retried every frame and a baseline hold the turn ahead of the state in turn. Their hold
   limits and the outbox together outlast the timeout, so only a state that takes the next slot
   ahead of all of them once it is two heartbeats late keeps the reading guest seated. */
static void test_a_late_heartbeat_goes_ahead_of_the_outbox_and_every_holder(void) {
    net_link_sim_config_t tiny = {.queue_messages = 1};
    coop_world_open(&world, 108, 1, &tiny);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    host.baseline_max = 4096;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.baseline_max = 4096;
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    net_link_conditions_t clean = {0}, slow = {.delay_ms = 200.0F};
    coop_world_conditions(&world, 0, &clean, &slow);
    coop_world_run(&world, 1.0);
    coop_log_clear(&world.guest_log[0]);
    coop_seat_t *path = &world.host->seat[1];
    run_host_every(0.3, 18);
    for (uint32_t i = 0; i < 11; i++) {
        const coop_wire_msg_t joined = {.kind = COOP_WIRE_JOINED, .seat = 2, .identity = 9000U + i};
        const coop_wire_msg_t left = {.kind = COOP_WIRE_LEFT, .seat = 2, .reason = COOP_CLOSE_LEFT};
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &joined));
        TEST_ASSERT_TRUE(coop_session_send_session(world.host, path, &left));
    }
    run_host_every(1.8, 18);
    static uint8_t baseline[3000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, 1, baseline, sizeof(baseline)));
    slow_records_sent = 0;
    world.on_tick = slow_record_every_tick;
    run_host_every(15.0, 18);
    TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a guest behind its outbox and two holders");
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_EQUAL_UINT32(0, path->outbox_count);
    TEST_ASSERT_EQUAL_UINT32(11, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_JOINED));
    TEST_ASSERT_EQUAL_UINT32(11, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_LEFT));
    coop_world_close(&world);
}

/* A record burst both ways that keeps the wire full for three timeouts, on a path 20 % above
   coop_session_stall_rate_min for state paced by coop_pace as the stand paces it: neither side is
   closed, and both acknowledge newer state after the burst. */
static coop_pace_t paced[2];
static uint32_t paced_records_left[2];
static uint32_t paced_records_in[2]; /* by side: host, guest; the world's log keeps too few */
static void count_paced_records(void *context, coop_world_t *w, int side, const coop_event_t *event) {
    (void)context;
    (void)w;
    paced_records_in[side == COOP_WORLD_HOST ? 0 : 1] += event->type == COOP_EVENT_RECORD ? 1U : 0U;
}
static void paced_state_and_records(void *context, coop_world_t *w, int side) {
    (void)context;
    static const uint8_t record[1000] = {5};
    static uint8_t state[1000];
    coop_session_t *session = side == COOP_WORLD_HOST ? w->host : w->guest[0];
    const int at = side == COOP_WORLD_HOST ? 0 : 1;
    const uint8_t seat = side == COOP_WORLD_HOST ? 1 : COOP_SEAT_HOST;
    coop_session_stats_t stats;
    coop_session_stats(session, &stats);
    coop_pace_update(&paced[at], &stats, net_link_sim_time(w->sim));
    if (!coop_session_seated(session, seat)) {
        return;
    }
    while (paced_records_left[at] > 0 && coop_session_send_record(session, seat, record, sizeof(record)) == COOP_SEND_OK) {
        paced_records_left[at]--;
    }
    if (coop_pace_due(&paced[at], seat, coop_session_tick(session))) {
        uint32_t size = coop_pace_budget(&paced[at], seat);
        size = size < coop_session_state_max(session) ? size : coop_session_state_max(session);
        (void)coop_session_send_state(session, seat, state, size, NULL);
    }
    coop_session_set_idle_ticks(session, coop_pace_idle_ticks(&paced[at]));
}

static void test_a_paced_sender_survives_a_record_burst_above_the_stall_rate(void) {
    coop_world_open(&world, 109, 1, NULL);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = 5.0F;
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    const coop_pace_config_t pace = {.tick_hz = 60, .budget_max = 980, .budget_min = 64};
    TEST_ASSERT_TRUE(coop_pace_init(&paced[0], &pace));
    TEST_ASSERT_TRUE(coop_pace_init(&paced[1], &pace));
    const uint32_t rate = STALL_RATE(world.host, &paced[0]) * 6U / 5U;
    const net_link_conditions_t above = {.rate_bytes_per_s = rate};
    coop_world_conditions(&world, 0, &above, &above);
    /* The records' share of the wire for three timeouts, 1000 bytes each. */
    const uint32_t records = (uint32_t)(3.0 * 5.0 * (double)rate * (double)COOP_LANE_WEIGHT_RECORDS / (double)(COOP_LANE_WEIGHT_RECORDS + COOP_LANE_WEIGHT_STATE) / 1000.0);
    coop_log_clear(&world.host_log);
    coop_log_clear(&world.guest_log[0]);
    paced_records_left[0] = paced_records_left[1] = records;
    paced_records_in[0] = paced_records_in[1] = 0;
    world.on_tick = paced_state_and_records;
    world.on_event = count_paced_records;
    for (int second = 0; second < 60; second++) {
        coop_world_run(&world, 1.0);
        TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a paced guest during a record burst");
        TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "a paced guest closed during a record burst");
        if (paced_records_in[0] == records && paced_records_in[1] == records) {
            break;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(records, paced_records_in[1]);
    TEST_ASSERT_EQUAL_UINT32(records, paced_records_in[0]);
    const coop_seat_t *at_host = &world.host->seat[1], *at_guest = &world.guest[0]->seat[COOP_SEAT_HOST];
    const uint32_t host_acked = at_host->ack_newest, guest_acked = at_guest->ack_newest;
    coop_world_run(&world, 2.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_TRUE_MESSAGE(at_host->ack_newest != host_acked, "the guest acknowledged nothing newer after the burst");
    TEST_ASSERT_TRUE_MESSAGE(at_guest->ack_newest != guest_acked, "the host acknowledged nothing newer after the burst");
    coop_world_close(&world);
}

/* Unreliable bytes the link holds back from `session` to `seat`. */
static uint32_t held_back(const coop_session_t *session, uint8_t seat) {
    net_link_stats_t stats;
    return net_link_stats(session->link, session->seat[seat].peer, &stats) ? stats.pending_unreliable_bytes : 0U;
}

/* Both sides paced, at full pace on an open path when it narrows to 20 % above the stall rate and
   records begin both ways: the pace steps down a hold at a time from the top, and every state
   packet queued meanwhile carries the same acknowledgement. The session sends no state into more
   than its queue cap, so neither side is closed and both acknowledge newer state after. */
static void paced_sustained_burst(uint64_t seed, float delay_ms, uint8_t interval_max) {
    coop_world_open(&world, seed, 1, NULL);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = 5.0F;
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    const coop_pace_config_t pace = {.tick_hz = 60, .budget_max = 980, .budget_min = 64, .interval_max = interval_max};
    TEST_ASSERT_TRUE(coop_pace_init(&paced[0], &pace));
    TEST_ASSERT_TRUE(coop_pace_init(&paced[1], &pace));
    const net_link_conditions_t open = {.delay_ms = delay_ms};
    coop_world_conditions(&world, 0, &open, &open);
    paced_records_left[0] = paced_records_left[1] = 0;
    paced_records_in[0] = paced_records_in[1] = 0;
    world.on_tick = paced_state_and_records;
    world.on_event = count_paced_records;
    coop_world_run(&world, 2.0);
    TEST_ASSERT_EQUAL_UINT32(980, coop_pace_budget(&paced[0], 1));
    const uint32_t rate = STALL_RATE(world.host, &paced[0]) * 6U / 5U;
    const net_link_conditions_t path = {.delay_ms = delay_ms, .rate_bytes_per_s = rate};
    coop_world_conditions(&world, 0, &path, &path);
    paced_records_left[0] = paced_records_left[1] = UINT32_MAX;
    /* What the cap admits at a tick's start, and the one packet the tick may add to it. */
    const uint32_t held_max = STATE_QUEUE_MAX(world.host) + net_link_max_unreliable(world.host->link);
    for (int step = 0; step < 20 * 60; step++) {
        coop_world_step(&world);
        TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a paced guest during sustained records");
        TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "a paced guest closed during sustained records");
        TEST_ASSERT_TRUE_MESSAGE(held_back(world.host, 1) < held_max && held_back(world.guest[0], COOP_SEAT_HOST) < held_max,
                                 "state packets queued behind each other with one acknowledgement");
    }
    TEST_ASSERT_TRUE(paced_records_in[0] > 0 && paced_records_in[1] > 0);
    paced_records_left[0] = paced_records_left[1] = 0;
    const coop_seat_t *at_host = &world.host->seat[1], *at_guest = &world.guest[0]->seat[COOP_SEAT_HOST];
    const uint32_t host_acked = at_host->ack_newest, guest_acked = at_guest->ack_newest;
    coop_world_run(&world, 3.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_TRUE_MESSAGE(at_host->ack_newest != host_acked, "the guest acknowledged nothing newer after the records");
    TEST_ASSERT_TRUE_MESSAGE(at_guest->ack_newest != guest_acked, "the host acknowledged nothing newer after the records");
    coop_world_close(&world);
}

static void test_paced_sides_with_50ms_delay_survive_sustained_records(void) { paced_sustained_burst(110, 50.0F, 2); }

static void test_paced_sides_with_100ms_delay_survive_sustained_records(void) { paced_sustained_burst(111, 100.0F, 2); }

/* The slowest pace the stand allows: its state alone is a few hundred bytes a second. */
static void test_slowest_paced_sides_with_60ms_delay_survive_sustained_records(void) { paced_sustained_burst(110, 60.0F, COOP_IDLE_TICKS_MAX); }

static bool guest_burst_due;
static uint32_t guest_burst_sent, guest_burst_held;

/* The paced flow, and once the guest's tick sends every state packet the flood limit allows. */
static void paced_with_one_full_tick(void *context, coop_world_t *w, int side) {
    paced_state_and_records(context, w, side);
    if (side != 0 || !guest_burst_due) {
        return;
    }
    guest_burst_due = false;
    static uint8_t full[1200];
    for (uint32_t i = 0; i < COOP_STATE_PER_TICK_DEFAULT; i++) {
        if (coop_session_send_state(w->guest[0], COOP_SEAT_HOST, full, coop_session_state_max(w->guest[0]), NULL) == COOP_SEND_OK) {
            guest_burst_sent++;
        }
        const uint32_t held = held_back(w->guest[0], COOP_SEAT_HOST);
        guest_burst_held = held > guest_burst_held ? held : guest_burst_held;
    }
}

/* One tick of as many full state packets as the flood limit allows, on a path at the stall rate
   under sustained records both ways: packets sent in the same tick count against the queue cap
   as they go, so the link never holds back more than the cap and one packet, and nobody is
   closed while the rest drains. */
static void test_a_tick_of_full_states_stays_within_the_queue_cap(void) {
    coop_world_open(&world, 117, 1, NULL);
    coop_side_config_t host = host_side();
    host.silence_timeout_s = 5.0F;
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    guest.silence_timeout_s = 5.0F;
    coop_world_join(&world, 0, &guest);
    world.on_tick = send_state;
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    const coop_pace_config_t pace = {.tick_hz = 60, .budget_max = 980, .budget_min = 64};
    TEST_ASSERT_TRUE(coop_pace_init(&paced[0], &pace));
    TEST_ASSERT_TRUE(coop_pace_init(&paced[1], &pace));
    const uint32_t rate = STALL_RATE(world.host, &paced[0]);
    const net_link_conditions_t path = {.rate_bytes_per_s = rate};
    coop_world_conditions(&world, 0, &path, &path);
    paced_records_left[0] = paced_records_left[1] = UINT32_MAX;
    paced_records_in[0] = paced_records_in[1] = 0;
    guest_burst_due = false;
    guest_burst_sent = guest_burst_held = 0;
    world.on_tick = paced_with_one_full_tick;
    world.on_event = count_paced_records;
    coop_world_run(&world, 5.0);
    const uint32_t held_max = STATE_QUEUE_MAX(world.guest[0]) + net_link_max_unreliable(world.guest[0]->link);
    guest_burst_due = true;
    for (int step = 0; step < 20 * 60; step++) {
        coop_world_step(&world);
        TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a guest behind its own full tick");
        TEST_ASSERT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE), "the guest closed behind its own full tick");
        TEST_ASSERT_TRUE_MESSAGE(guest_burst_held <= held_max && held_back(world.guest[0], COOP_SEAT_HOST) <= held_max,
                                 "one tick's state packets queued past the cap");
    }
    TEST_ASSERT_FALSE(guest_burst_due);
    TEST_ASSERT_TRUE(guest_burst_sent > 0);
    TEST_ASSERT_TRUE(paced_records_in[0] > 0 && paced_records_in[1] > 0);
    coop_world_close(&world);
}

/* The guest polls no unreliable packet for ten seconds, so the link refuses every state packet
   after the first while reliable room is plenty. A notice every tenth of a second outgrows the
   outbox within the hold unless a refused overdue heartbeat yields the rest of its tick to it. */
static void test_a_refused_overdue_heartbeat_holds_back_no_one(void) {
    net_link_sim_config_t config = {.max_unreliable_bytes = 1200, .unreliable_queue_bytes = 1200, .reliable_queue_bytes = 262144, .queue_messages = 2048};
    coop_world_open(&world, 112, 1, &config);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    net_link_conditions_t clean = {0}, held = {.reorder = 1.0F, .reorder_ms = 10000.0F};
    coop_world_conditions(&world, 0, &clean, &held);
    coop_log_clear(&world.guest_log[0]);
    static uint8_t big[1200];
    coop_send_result_t sent = COOP_SEND_DROPPED;
    for (int step = 0; step < 60 && sent != COOP_SEND_OK; step++) {
        coop_world_step(&world);
        sent = coop_session_send_state(world.host, 1, big, coop_session_state_max(world.host) - 64U, NULL); /* room for a held heartbeat or two */
    }
    TEST_ASSERT_EQUAL(COOP_SEND_OK, sent);
    coop_seat_t *path = &world.host->seat[1];
    slow_records_sent = 0;
    world.on_tick = slow_record_every_tick;
    uint32_t notices = 0;
    for (int tenth = 0; tenth < 120; tenth++) {
        {
            const coop_wire_msg_t joined = {.kind = COOP_WIRE_JOINED, .seat = 2, .identity = 9500U + (uint32_t)tenth};
            const coop_wire_msg_t left = {.kind = COOP_WIRE_LEFT, .seat = 2, .reason = COOP_CLOSE_LEFT};
            TEST_ASSERT_TRUE_MESSAGE(coop_session_send_session(world.host, path, notices % 2 == 0 ? &joined : &left), "the outbox filled behind a refused heartbeat");
            notices++;
        }
        coop_world_run(&world, 0.1);
        TEST_ASSERT_NULL_MESSAGE(host_left(1), "the host closed a guest behind a refused heartbeat");
    }
    coop_world_run(&world, 3.0);
    TEST_ASSERT_NULL(host_left(1));
    TEST_ASSERT_NULL(coop_log_find(&world.guest_log[0], COOP_EVENT_CLOSED, COOP_SEAT_NONE));
    TEST_ASSERT_EQUAL_UINT32(0, path->outbox_count);
    TEST_ASSERT_EQUAL_UINT32(notices, coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_JOINED) + coop_log_count(&world.guest_log[0], COOP_EVENT_SEAT_LEFT));
    TEST_ASSERT_TRUE(slow_records_sent > 0);
    coop_world_close(&world);
}

/* The stall rate covers one largest reliable message a heartbeat at the records' share: the
   simulator sends a record whole, and the state behind it waits for all of it. */
static void test_the_stall_rate_covers_one_largest_record(void) {
    coop_world_open(&world, 113, 1, NULL);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_pace_t pace;
    TEST_ASSERT_TRUE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 980, .budget_min = 64, .interval_max = 16}));
    const double rate = (double)STALL_RATE(world.host, &pace);
    const double records_share = rate * (double)COOP_LANE_WEIGHT_RECORDS / (double)(COOP_LANE_WEIGHT_RECORDS + COOP_LANE_WEIGHT_STATE);
    TEST_ASSERT_EQUAL_UINT32(COOP_RELIABLE_CAP, world.host->reliable_max);
    TEST_ASSERT_TRUE_MESSAGE(records_share * (double)COOP_HEARTBEAT_S >= (double)COOP_RELIABLE_CAP, "one largest record takes longer than a heartbeat at the stall rate");
    coop_world_close(&world);
}

/* A clock that starts below zero runs as any other: the handshake, heartbeats and round trips. */
static void test_a_clock_below_zero_runs_timers_and_heartbeats(void) {
    coop_world_open(&world, 114, 1, NULL);
    world.origin_s = -1000.0;
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    coop_world_run(&world, 1.0);
    TEST_ASSERT_EQUAL_UINT8(1, welcomed_seat(0));
    const coop_seat_t *at_host = &world.host->seat[1], *at_guest = &world.guest[0]->seat[COOP_SEAT_HOST];
    const uint32_t from_guest = at_host->recv.newest, from_host = at_guest->recv.newest;
    coop_world_run(&world, 3.0 * (double)COOP_HEARTBEAT_S);
    TEST_ASSERT_TRUE(world.host->now_s < 0.0);
    TEST_ASSERT_TRUE_MESSAGE(at_host->recv.newest - from_guest >= 2U && at_guest->recv.newest - from_host >= 2U, "no heartbeats below zero");
    TEST_ASSERT_TRUE(host_stats_of(1).rtt_ms > 0.0F);
    coop_world_close(&world);
}

/* A guest seated seconds after the host started: on its first ticks neither side's path to the
   other reads a heartbeat as two heartbeats late. */
static void test_a_late_seat_starts_with_no_overdue_heartbeat(void) {
    coop_world_open(&world, 115, 1, NULL);
    coop_side_config_t host = host_side();
    coop_world_host(&world, &host);
    coop_world_run(&world, 3.0);
    coop_side_config_t guest = guest_side(GUEST_ID);
    coop_world_join(&world, 0, &guest);
    for (int step = 0; step < 600 && !(coop_session_seated(world.host, 1) && coop_session_seated(world.guest[0], COOP_SEAT_HOST)); step++) {
        coop_world_step(&world);
    }
    TEST_ASSERT_TRUE(coop_session_seated(world.guest[0], COOP_SEAT_HOST));
    for (int step = 0; step < 30; step++) {
        coop_world_step(&world);
        TEST_ASSERT_FALSE_MESSAGE(world.host->seat[1].slots.beat_overdue || world.host->seat[1].slots.beat_jumped, "the host's new path started overdue");
        TEST_ASSERT_FALSE_MESSAGE(world.guest[0]->seat[COOP_SEAT_HOST].slots.beat_overdue || world.guest[0]->seat[COOP_SEAT_HOST].slots.beat_jumped, "the guest's new path started overdue");
    }
    coop_world_close(&world);
}

/* A peer that restarted its numbers: the packet that restarts the window by its tick is the
   newest, and its acknowledgement counts. */
static void test_the_packet_that_restarts_the_window_acknowledges(void) {
    seat_one(116, NULL);
    world.on_tick = NULL;
    coop_seat_t *path = &world.host->seat[1];
    static const uint8_t payload[4] = {1};
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_state(world.host, 1, payload, sizeof(payload), NULL));
    const uint32_t sent = path->send.next - 1U;
    const uint32_t ahead = path->recv.newest + 1000U;
    const coop_wire_msg_t far = {.kind = COOP_WIRE_STATE, .number = ahead, .tick = path->recv.newest_tick + 10U};
    coop_seat_take_state(world.host, path, &far, 1);
    TEST_ASSERT_EQUAL_UINT32(ahead, path->recv.newest);
    const coop_wire_msg_t restart = {.kind = COOP_WIRE_STATE, .number = ahead - 1000U, .tick = path->recv.newest_tick + 100U, .has_ack = true, .ack = sent};
    coop_seat_take_state(world.host, path, &restart, 1);
    TEST_ASSERT_EQUAL_UINT32(ahead - 1000U, path->recv.newest);
    TEST_ASSERT_TRUE(path->ack_known);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(sent, path->ack_newest, "the restarting packet's acknowledgement was ignored");
    coop_world_close(&world);
}


int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_guest_stalled_shorter_than_the_timeout_keeps_its_seat);
    RUN_TEST(test_a_stalled_side_offers_no_round_trip_sample_for_what_waited);
    RUN_TEST(test_a_guest_stalled_past_the_timeout_is_closed_with_timeout_and_returns_to_its_seat);
    RUN_TEST(test_a_guest_whose_host_went_silent_closes_with_timeout);
    RUN_TEST(test_records_past_the_links_room_are_refused_not_fatal);
    RUN_TEST(test_a_deaf_guest_is_closed_with_stalled_once_nothing_was_taken_for_the_timeout);
    RUN_TEST(test_a_flooding_guest_reaches_the_game_at_a_bounded_rate);
    RUN_TEST(test_a_silence_timeout_out_of_range_is_refused);
    RUN_TEST(test_an_honest_burst_of_largest_records_is_no_stall);
    RUN_TEST(test_a_fresh_join_on_a_long_running_host_is_no_stall);
    RUN_TEST(test_a_baseline_on_a_small_link_is_no_stall);
    RUN_TEST(test_the_hosts_own_stall_is_no_guests_stall);
    RUN_TEST(test_a_slow_channel_is_never_a_stall);
    RUN_TEST(test_a_fresh_seat_reads_its_first_state_packets);
    RUN_TEST(test_the_flood_allowance_counts_exactly_after_a_long_gap);
    RUN_TEST(test_heartbeats_come_whatever_the_senders_timeout);
    RUN_TEST(test_a_sides_own_pause_restarts_its_silence_clock);
    RUN_TEST(test_a_link_too_small_for_three_largest_messages_is_refused);
    RUN_TEST(test_stalled_follows_what_the_guests_game_acknowledged);
    RUN_TEST(test_heartbeats_follow_the_clock_through_slow_frames);
    RUN_TEST(test_acknowledgements_past_the_fate_window_still_count);
    RUN_TEST(test_a_cut_the_link_cannot_take_waits_in_the_outbox);
    RUN_TEST(test_notices_during_a_freeze_wait_in_the_outbox);
    RUN_TEST(test_a_deaf_guests_full_outbox_closes_it);
    RUN_TEST(test_acknowledgements_after_a_large_burst_still_count);
    RUN_TEST(test_a_refused_hello_is_sent_again);
    RUN_TEST(test_no_heartbeat_goes_to_a_seat_without_a_path);
    RUN_TEST(test_an_overdue_path_takes_the_games_state);
    RUN_TEST(test_each_overdue_path_takes_the_games_state);
    RUN_TEST(test_a_refused_state_on_the_overdue_turn_leaves_the_heartbeat);
    RUN_TEST(test_a_state_held_back_by_the_outbox_takes_no_number);
    RUN_TEST(test_a_reordered_acknowledgement_moves_nothing);
    RUN_TEST(test_a_long_run_of_local_drops_leaves_the_acknowledgements_whole);
    RUN_TEST(test_one_message_slot_leaves_room_for_baselines_and_records);
    RUN_TEST(test_state_sent_ahead_of_records_leaves_them_a_message_slot);
    RUN_TEST(test_a_stale_packet_marks_no_fate);
    RUN_TEST(test_refused_records_every_tick_leave_the_heartbeat);
    RUN_TEST(test_a_long_baseline_leaves_the_heartbeat);
    RUN_TEST(test_state_every_tick_leaves_room_for_a_baseline);
    RUN_TEST(test_a_due_heartbeat_goes_before_records);
    RUN_TEST(test_a_duplicate_with_an_old_tick_acknowledges_nothing);
    RUN_TEST(test_a_long_unacknowledged_burst_stays_inside_the_window);
    RUN_TEST(test_a_long_loss_burst_recovers);
    RUN_TEST(test_a_record_goes_at_one_tick_a_second);
    RUN_TEST(test_a_reordered_old_guest_packet_marks_nothing_after_65536_packets);
    RUN_TEST(test_one_slot_at_one_tick_a_second_shares_heartbeats_and_reliable_work);
    RUN_TEST(test_reliable_backpressure_holds_back_neither_state_nor_heartbeat);
    RUN_TEST(test_a_record_goes_with_frames_two_seconds_apart);
    RUN_TEST(test_the_games_state_is_the_heartbeat_at_one_tick_a_second);
    RUN_TEST(test_a_dropped_record_at_long_frames_holds_back_no_heartbeat);
    RUN_TEST(test_an_acknowledgement_of_a_number_never_sent_is_no_progress);
    RUN_TEST(test_records_sent_before_state_every_tick_leave_the_state_its_turn);
    RUN_TEST(test_a_claim_left_at_two_second_host_ticks_ends_before_the_guest_times_out);
    RUN_TEST(test_records_behind_state_go_while_the_slot_drains_slowly);
    RUN_TEST(test_a_baseline_behind_state_completes_while_the_slot_drains_slowly);
    RUN_TEST(test_a_burst_longer_on_the_wire_than_the_timeout_is_no_stall);
    RUN_TEST(test_a_guests_burst_longer_on_the_wire_than_the_timeout_is_no_stall);
    RUN_TEST(test_bursts_both_ways_longer_on_the_wire_than_the_timeout_close_nobody);
    RUN_TEST(test_a_long_outbox_on_a_slow_slot_leaves_the_heartbeat);
    RUN_TEST(test_a_record_retried_behind_a_long_outbox_leaves_the_heartbeat);
    RUN_TEST(test_notices_behind_a_newcomers_roster_leave_the_heartbeat);
    RUN_TEST(test_a_late_heartbeat_goes_ahead_of_the_outbox_and_every_holder);
    RUN_TEST(test_a_paced_sender_survives_a_record_burst_above_the_stall_rate);
    RUN_TEST(test_paced_sides_with_50ms_delay_survive_sustained_records);
    RUN_TEST(test_paced_sides_with_100ms_delay_survive_sustained_records);
    RUN_TEST(test_slowest_paced_sides_with_60ms_delay_survive_sustained_records);
    RUN_TEST(test_a_tick_of_full_states_stays_within_the_queue_cap);
    RUN_TEST(test_a_refused_overdue_heartbeat_holds_back_no_one);
    RUN_TEST(test_the_stall_rate_covers_one_largest_record);
    RUN_TEST(test_a_clock_below_zero_runs_timers_and_heartbeats);
    RUN_TEST(test_a_late_seat_starts_with_no_overdue_heartbeat);
    RUN_TEST(test_the_packet_that_restarts_the_window_acknowledges);
    return UNITY_END();
}
