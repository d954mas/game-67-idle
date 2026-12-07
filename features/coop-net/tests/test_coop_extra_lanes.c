#include "coop_test_world.h"
#include "coop_session_internal.h"
#include "coop_wire.h"
#include "features/coop_net/coop_capture_report.h"
#include "features/coop_net/coop_pace.h"
#include "features/net_link/net_link_capture.h"
#include "unity.h"

#include <stdio.h>
#include <string.h>

/* Extra lanes carry the game's own traffic beside the session's: passed through from seated
   peers, dropped from anyone else, never parsed, never counted as hearing from the peer. */

void setUp(void) {}
void tearDown(void) {}

enum { BUILD = 9, LANE_EXTRA = COOP_LANE_COUNT, EXTRA_SIZE = 40 };
#define CAPTURE_FILE "coop_extra_lanes.nlcp"

static coop_world_t world;

static net_link_sim_config_t extra_config(void) {
    net_link_sim_config_t config = {0};
    config.lanes.count = COOP_LANE_COUNT + 1;
    config.lanes.priority[LANE_EXTRA] = 0;
    config.lanes.weight[LANE_EXTRA] = COOP_LANE_WEIGHT_EXTRA;
    return config;
}

static coop_side_config_t guest_side(int guest) {
    return (coop_side_config_t){.identity = 401 + (uint64_t)guest, .player_key = 1 + (uint64_t)guest, .build_key = BUILD, .extra_lanes = 1,
                                .baseline_max = 65536};
}

static void seat_two(float host_silence_s) {
    net_link_sim_config_t config = extra_config();
    coop_world_open(&world, 31, 4, &config);
    coop_side_config_t host = {.seats = 4, .build_key = BUILD, .extra_lanes = 1, .baseline_max = 65536, .silence_timeout_s = host_silence_s};
    coop_world_host(&world, &host);
    for (int guest = 0; guest < 2; guest++) {
        coop_side_config_t side = guest_side(guest);
        coop_world_join(&world, guest, &side);
        coop_world_run(&world, 0.2);
        TEST_ASSERT_NOT_EQUAL(COOP_SEAT_NONE, coop_session_seat(world.guest[guest]));
    }
}

static void send_extra_with(net_link_t *link, net_link_peer_t peer, uint8_t tag, uint32_t flags) {
    uint8_t bytes[EXTRA_SIZE];
    memset(bytes, tag, sizeof(bytes));
    TEST_ASSERT_EQUAL_INT(NET_LINK_SEND_OK, net_link_send(link, peer, LANE_EXTRA, flags, bytes, sizeof(bytes)));
}

static void send_extra(net_link_t *link, net_link_peer_t peer, uint8_t tag) {
    send_extra_with(link, peer, tag, NET_LINK_SEND_UNRELIABLE | NET_LINK_SEND_NO_DELAY);
}

static void send_wire(raw_end_t *raw, coop_wire_msg_t msg) {
    uint8_t bytes[512];
    uint32_t size = coop_wire_write(&msg, bytes, sizeof(bytes));
    uint8_t lane = 0;
    bool reliable = false;
    TEST_ASSERT_TRUE(size > 0 && coop_wire_route(msg.kind, &lane, &reliable));
    TEST_ASSERT_EQUAL_INT(NET_LINK_SEND_OK, net_link_send(raw->link, raw->peer, lane, reliable ? NET_LINK_SEND_RELIABLE : NET_LINK_SEND_UNRELIABLE, bytes, size));
}

static void step_with(raw_end_t *raw, int steps) {
    for (int step = 0; step < steps; step++) {
        coop_world_step(&world);
        raw_poll(raw);
    }
}

static uint32_t extra_from(const coop_log_t *log, uint8_t seat, uint8_t tag) {
    uint32_t count = 0;
    uint32_t kept = log->count < COOP_WORLD_LOG ? log->count : COOP_WORLD_LOG;
    for (uint32_t i = 0; i < kept; i++) {
        const coop_logged_t *item = &log->items[i];
        count += item->event.type == COOP_EVENT_EXTRA && item->event.seat == seat && item->data[0] == tag ? 1U : 0U;
    }
    return count;
}

static int index_of(const coop_log_t *log, coop_event_type_t type, uint8_t first_byte) {
    uint32_t kept = log->count < COOP_WORLD_LOG ? log->count : COOP_WORLD_LOG;
    for (uint32_t i = 0; i < kept; i++) {
        const coop_logged_t *item = &log->items[i];
        if (item->event.type == type && (type == COOP_EVENT_BASELINE || item->data[0] == first_byte)) {
            return (int)i;
        }
    }
    return -1;
}

static void test_seated_peers_pass_extra_lanes_both_ways(void) {
    seat_two(0.0F);
    const uint8_t seat0 = coop_session_seat(world.guest[0]), seat1 = coop_session_seat(world.guest[1]);
    send_extra(world.guest_link[0], coop_session_peer(world.guest[0], COOP_SEAT_HOST), 0xA1);
    send_extra(world.host_link, coop_session_peer(world.host, seat1), 0xB2);
    coop_world_run(&world, 0.2);
    const coop_logged_t *at_host = coop_log_find(&world.host_log, COOP_EVENT_EXTRA, seat0);
    TEST_ASSERT_NOT_NULL(at_host);
    TEST_ASSERT_EQUAL_UINT8(LANE_EXTRA, at_host->event.lane);
    TEST_ASSERT_EQUAL_UINT32(EXTRA_SIZE, at_host->event.size);
    TEST_ASSERT_EQUAL_HEX8(0xA1, at_host->data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xA1, at_host->data[EXTRA_SIZE - 1]);
    TEST_ASSERT_EQUAL_UINT32(1, extra_from(&world.guest_log[1], COOP_SEAT_HOST, 0xB2));
    TEST_ASSERT_EQUAL_UINT32(0, coop_log_count(&world.guest_log[0], COOP_EVENT_EXTRA));
    TEST_ASSERT_EQUAL_UINT32(0, coop_log_count(&world.host_log, COOP_EVENT_SEAT_LEFT));
    TEST_ASSERT_EQUAL_UINT32(0, coop_log_count(&world.guest_log[0], COOP_EVENT_CLOSED));
    coop_world_close(&world);
}

static void test_a_peer_still_greeting_is_dropped_without_a_close(void) {
    net_link_sim_config_t config = extra_config();
    coop_world_open(&world, 32, 4, &config);
    coop_side_config_t host = {.seats = 4, .build_key = BUILD, .extra_lanes = 1};
    coop_world_host(&world, &host);
    raw_end_t raw = {.link = net_link_sim_guest(world.sim, 777)};
    TEST_ASSERT_NOT_NULL(raw.link);
    for (int step = 0; step < 30 && !raw.connected; step++) {
        step_with(&raw, 1);
    }
    TEST_ASSERT_TRUE(raw.connected);
    for (int i = 0; i < 10; i++) {
        send_extra(raw.link, raw.peer, 0xC3);
        step_with(&raw, 3);
    }
    TEST_ASSERT_FALSE(raw.disconnected);
    TEST_ASSERT_EQUAL_UINT32(0, coop_log_count(&world.host_log, COOP_EVENT_EXTRA));
    send_wire(&raw, (coop_wire_msg_t){.kind = COOP_WIRE_HELLO, .protocol = COOP_SESSION_PROTOCOL, .build_key = BUILD, .player_key = 7});
    for (int step = 0; step < 30 && raw.messages == 0; step++) {
        step_with(&raw, 1);
    }
    TEST_ASSERT_EQUAL_UINT32(1, coop_log_count(&world.host_log, COOP_EVENT_SEAT_JOINED));
    send_extra(raw.link, raw.peer, 0xC4);
    step_with(&raw, 5);
    TEST_ASSERT_EQUAL_UINT32(1, extra_from(&world.host_log, 1, 0xC4));
    TEST_ASSERT_EQUAL_UINT32(0, extra_from(&world.host_log, 1, 0xC3));
    TEST_ASSERT_FALSE(raw.disconnected);
    net_link_destroy(raw.link);
    coop_world_close(&world);
}

static void test_a_guest_hears_extra_only_once_the_hosts_seat_joined(void) {
    net_link_sim_config_t config = extra_config();
    coop_world_open(&world, 33, 4, &config);
    raw_end_t host_end = {.link = net_link_sim_host(world.sim, COOP_WORLD_HOST_IDENTITY, 4)};
    TEST_ASSERT_NOT_NULL(host_end.link);
    coop_side_config_t side = guest_side(0);
    coop_world_join(&world, 0, &side);
    for (int step = 0; step < 30 && host_end.messages == 0; step++) {
        step_with(&host_end, 1);
    }
    TEST_ASSERT_TRUE(host_end.connected && host_end.messages > 0); /* the hello */
    send_extra(host_end.link, host_end.peer, 0xD1);
    step_with(&host_end, 5);
    send_wire(&host_end, (coop_wire_msg_t){.kind = COOP_WIRE_WELCOME, .seat = 1, .seats = 4, .tick = 500, .tick_hz = 60});
    step_with(&host_end, 5);
    send_extra(host_end.link, host_end.peer, 0xD2);
    step_with(&host_end, 5);
    send_wire(&host_end, (coop_wire_msg_t){.kind = COOP_WIRE_JOINED, .seat = COOP_SEAT_HOST, .identity = COOP_WORLD_HOST_IDENTITY});
    step_with(&host_end, 5);
    send_extra(host_end.link, host_end.peer, 0xD3);
    step_with(&host_end, 5);
    const coop_log_t *log = &world.guest_log[0];
    TEST_ASSERT_EQUAL_UINT32(1, coop_log_count(log, COOP_EVENT_WELCOME));
    TEST_ASSERT_EQUAL_UINT32(0, coop_log_count(log, COOP_EVENT_CLOSED));
    TEST_ASSERT_EQUAL_UINT32(1, coop_log_count(log, COOP_EVENT_EXTRA));
    TEST_ASSERT_EQUAL_UINT32(1, extra_from(log, COOP_SEAT_HOST, 0xD3));
    TEST_ASSERT_TRUE(index_of(log, COOP_EVENT_SEAT_JOINED, 0) < index_of(log, COOP_EVENT_EXTRA, 0xD3));
    TEST_ASSERT_FALSE(host_end.disconnected);
    coop_world_drop(&world, 0);
    net_link_destroy(host_end.link);
    coop_world_close(&world);
}

static void test_extra_traffic_never_keeps_a_silent_peer_seated(void) {
    seat_two(COOP_SILENCE_TIMEOUT_MIN_S);
    const uint8_t seat0 = coop_session_seat(world.guest[0]);
    const net_link_peer_t to_host = coop_session_peer(world.guest[0], COOP_SEAT_HOST);
    world.frozen |= 1U; /* guest 0's game stops; only its extra lane keeps talking */
    coop_world_step(&world);
    const double heard = world.host->seat[seat0].heard_s;
    bool left = false;
    for (int step = 0; step < 60 * 8 && !left; step++) {
        send_extra(world.guest_link[0], to_host, 0xF0);
        net_link_flush(world.guest_link[0]);
        coop_world_step(&world);
        left = coop_log_find(&world.host_log, COOP_EVENT_SEAT_LEFT, seat0) != NULL;
        if (world.host->seat[seat0].seated) {
            TEST_ASSERT_TRUE(heard == world.host->seat[seat0].heard_s);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(left, "a peer talking only on an extra lane stayed seated");
    const uint32_t reason = coop_log_find(&world.host_log, COOP_EVENT_SEAT_LEFT, seat0)->event.reason;
    TEST_ASSERT_TRUE(reason == COOP_CLOSE_TIMEOUT || reason == COOP_CLOSE_STALLED);
    TEST_ASSERT_TRUE(extra_from(&world.host_log, seat0, 0xF0) > 100);
    coop_world_close(&world);
}

static void test_extra_from_the_host_is_not_held_behind_a_baseline(void) {
    seat_two(0.0F);
    const uint8_t seat0 = coop_session_seat(world.guest[0]);
    coop_world_conditions(&world, 0, NULL, &(net_link_conditions_t){.rate_bytes_per_s = 20000});
    static uint8_t baseline[60000];
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(world.host, seat0, baseline, sizeof(baseline)));
    const uint8_t record = 0x77;
    TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, seat0, &record, 1));
    coop_world_step(&world);
    /* Queued, not NO_DELAY: the simulator sends a baseline piece whole, and its debt would hold
       a NO_DELAY message past the limit. */
    send_extra_with(world.host_link, coop_session_peer(world.host, seat0), 0xE5, NET_LINK_SEND_UNRELIABLE);
    for (int step = 0; step < 60 * 6 && !coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_NONE); step++) {
        coop_world_step(&world);
    }
    coop_world_run(&world, 0.1);
    const coop_log_t *log = &world.guest_log[0];
    const int extra = index_of(log, COOP_EVENT_EXTRA, 0xE5), base = index_of(log, COOP_EVENT_BASELINE, 0), held = index_of(log, COOP_EVENT_RECORD, record);
    TEST_ASSERT_TRUE(extra >= 0 && base >= 0 && held >= 0);
    TEST_ASSERT_TRUE_MESSAGE(extra < base && base < held, "extra waited in the hold, or the record did not");
    coop_world_close(&world);
}

static void test_a_lane_past_the_extra_lanes_breaks_the_protocol(void) {
    seat_two(0.0F);
    const uint8_t seat0 = coop_session_seat(world.guest[0]);
    const uint8_t bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    net_link_event_t at_host = {.type = NET_LINK_EVENT_MESSAGE, .peer = coop_session_peer(world.host, seat0), .identity = 401, .lane = LANE_EXTRA + 1, .data = bytes, .size = 8};
    coop_host_handle(world.host, &at_host);
    net_link_event_t at_guest = {.type = NET_LINK_EVENT_MESSAGE, .peer = coop_session_peer(world.guest[1], COOP_SEAT_HOST), .identity = COOP_WORLD_HOST_IDENTITY,
                                 .lane = LANE_EXTRA + 1, .data = bytes, .size = 8};
    coop_guest_handle(world.guest[1], &at_guest);
    coop_world_run(&world, 0.3);
    const coop_logged_t *left = coop_log_find(&world.host_log, COOP_EVENT_SEAT_LEFT, seat0);
    TEST_ASSERT_NOT_NULL(left);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, left->event.reason);
    const coop_logged_t *closed = coop_log_find(&world.guest_log[1], COOP_EVENT_CLOSED, COOP_SEAT_NONE);
    TEST_ASSERT_NOT_NULL(closed);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_FORMAT, closed->event.reason);
    coop_world_close(&world);
}

static void test_the_capture_report_counts_extra_lanes(void) {
    net_link_capture_t *capture = net_link_capture_open(CAPTURE_FILE, 0);
    TEST_ASSERT_NOT_NULL(capture);
    net_link_capture_set_time(capture, 1.0);
    seat_two(0.0F);
    net_link_capture_attach(world.host_link, capture, 0);
    net_link_capture_attach(world.guest_link[0], capture, 1);
    const uint8_t seat0 = coop_session_seat(world.guest[0]);
    for (int i = 1; i <= 30; i++) {
        send_extra(world.guest_link[0], coop_session_peer(world.guest[0], COOP_SEAT_HOST), 0x31);
        send_extra(world.host_link, coop_session_peer(world.host, seat0), 0x32);
        net_link_capture_set_time(capture, 1.0 + i * world.dt);
        coop_world_step(&world);
    }
    coop_world_run(&world, 0.1);
    coop_world_close(&world);
    net_link_capture_close(capture);
    static coop_capture_report_t report;
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    remove(CAPTURE_FILE);
    TEST_ASSERT_EQUAL_UINT64(0, report.refused);
    TEST_ASSERT_EQUAL_UINT64(30U * EXTRA_SIZE, report.up[0].bytes[LANE_EXTRA]);
    TEST_ASSERT_EQUAL_UINT64(30U * EXTRA_SIZE, report.up[1].bytes[LANE_EXTRA]);
    TEST_ASSERT_EQUAL_UINT64(30U * EXTRA_SIZE, report.down[0].bytes[LANE_EXTRA]);
    TEST_ASSERT_TRUE(report.up[0].worst_lane_bytes_per_s[LANE_EXTRA] > 0.0);
    TEST_ASSERT_TRUE(report.up[0].mean_bytes_per_s * (report.last_s - report.first_s + report.window_s) >= 30.0 * (double)EXTRA_SIZE);
    char text[4096];
    coop_capture_report_format(text, sizeof(text), &report);
    TEST_ASSERT_NOT_NULL(strstr(text, "x3"));
    TEST_ASSERT_NULL(strstr(text, "x4"));
}

static void test_stall_rate_counts_the_extra_lanes_weight(void) {
    coop_pace_t pace;
    TEST_ASSERT_TRUE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 600, .budget_min = 100, .interval_max = 4}));
    coop_world_open(&world, 34, 2, NULL);
    coop_side_config_t plain = {.seats = 2, .build_key = BUILD};
    const uint32_t without = coop_session_stall_rate_min(coop_world_host(&world, &plain), &pace);
    coop_world_close(&world);
    net_link_sim_config_t config = extra_config();
    coop_world_open(&world, 34, 2, &config);
    coop_side_config_t extra = {.seats = 2, .build_key = BUILD, .extra_lanes = 1};
    const uint32_t with = coop_session_stall_rate_min(coop_world_host(&world, &extra), &pace);
    coop_world_close(&world);
    const double shared = (double)(COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS);
    const double expected = (double)without * (shared + (double)COOP_LANE_WEIGHT_EXTRA) / shared;
    TEST_ASSERT_TRUE(without > 0);
    TEST_ASSERT_TRUE((double)with >= expected - 2.0 && (double)with <= expected + 2.0);
}

static void test_configs_without_matching_lanes_are_refused(void) {
    net_link_sim_config_t config = extra_config();
    coop_world_open(&world, 35, 2, &config);
    world.host_link = net_link_sim_host(world.sim, COOP_WORLD_HOST_IDENTITY, 2);
    coop_session_config_t host = {.link = world.host_link, .seats = 2, .build_key = BUILD, .tick_hz = 60, .extra_lanes = 1};
    TEST_ASSERT_NULL(coop_session_config_error(&host, true));
    host.extra_lanes = 0;
    TEST_ASSERT_NOT_NULL(coop_session_config_error(&host, true));
    host.extra_lanes = 2;
    TEST_ASSERT_NOT_NULL(coop_session_config_error(&host, true));
    host.extra_lanes = NET_LINK_LANES_MAX - COOP_LANE_COUNT + 1;
    TEST_ASSERT_NOT_NULL(coop_session_config_error(&host, true));
    TEST_ASSERT_NULL(coop_session_host(&host));
    coop_world_close(&world);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_seated_peers_pass_extra_lanes_both_ways);
    RUN_TEST(test_a_peer_still_greeting_is_dropped_without_a_close);
    RUN_TEST(test_a_guest_hears_extra_only_once_the_hosts_seat_joined);
    RUN_TEST(test_extra_traffic_never_keeps_a_silent_peer_seated);
    RUN_TEST(test_extra_from_the_host_is_not_held_behind_a_baseline);
    RUN_TEST(test_a_lane_past_the_extra_lanes_breaks_the_protocol);
    RUN_TEST(test_the_capture_report_counts_extra_lanes);
    RUN_TEST(test_stall_rate_counts_the_extra_lanes_weight);
    RUN_TEST(test_configs_without_matching_lanes_are_refused);
    return UNITY_END();
}
