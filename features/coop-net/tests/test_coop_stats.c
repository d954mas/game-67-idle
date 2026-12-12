#define _CRT_SECURE_NO_WARNINGS
#include "coop_test_world.h"
#include "features/coop_net/coop_capture_report.h"
#include "features/net_link/net_link_capture.h"
#include "unity.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static coop_world_t world;
static const uint8_t BASE_KEY[] = {'b', 'a', 's', 'e'};
#define BUILD 0x5eed5eedULL
#define CAPTURE_FILE "test_coop_stats.nlcp"

/* The host greets each guest with a baseline at once, so its pieces race the welcome. */
static uint8_t s_baseline[3000];
static void baseline_on_join(void *context, coop_world_t *w, int side, const coop_event_t *event) {
    (void)context;
    if (side == -1 && event->type == COOP_EVENT_SEAT_JOINED) {
        TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_baseline(w->host, event->seat, s_baseline, sizeof(s_baseline)));
    }
}

/* Whatever overtakes the welcome on a lossy path (a baseline's pieces, state packets) was sent
   on the seated path and counts on the guest as on the host: the welcome resets the path but
   keeps what it has received. */
static void test_bytes_that_overtake_the_welcome_still_count(void) {
    for (uint64_t seed = 1; seed <= 24; seed++) {
        coop_world_open(&world, seed, 2, NULL);
        world.on_event = baseline_on_join;
        coop_side_config_t host = {.seats = 2, .build_key = BUILD, .world_key = BASE_KEY, .world_key_size = sizeof(BASE_KEY), .baseline_max = 4096};
        coop_world_host(&world, &host);
        coop_side_config_t side = {.identity = 401, .player_key = 1, .build_key = BUILD, .baseline_max = 4096};
        coop_world_join(&world, 0, &side);
        net_link_conditions_t clean = {0}, lossy = {.delay_ms = 20.0F, .jitter_ms = 30.0F, .loss = 0.5F, .retransmit_ms = 150.0F};
        coop_world_conditions(&world, 0, &clean, &lossy);
        coop_world_run(&world, 4.0);
        TEST_ASSERT_NOT_NULL_MESSAGE(coop_log_find(&world.guest_log[0], COOP_EVENT_BASELINE, COOP_SEAT_HOST), "the baseline arrived");
        static coop_session_stats_t h, g;
        coop_session_stats(world.host, &h);
        coop_session_stats(world.guest[0], &g);
        char why[64];
        (void)snprintf(why, sizeof(why), "seed %llu", (unsigned long long)seed);
        TEST_ASSERT_EQUAL_UINT64_MESSAGE(h.seats[1].sent_bytes[COOP_LANE_BASELINE], g.seats[0].received_bytes[COOP_LANE_BASELINE], why);
        TEST_ASSERT_EQUAL_UINT64_MESSAGE(h.seats[1].sent_bytes[COOP_LANE_RECORDS], g.seats[0].received_bytes[COOP_LANE_RECORDS], why);
        coop_world_close(&world);
    }
}

static void seat_three_guests(net_link_capture_t *capture) {
    coop_world_open(&world, 7, 6, NULL);
    coop_side_config_t host = {.seats = 4, .build_key = BUILD, .world_key = BASE_KEY, .world_key_size = sizeof(BASE_KEY)};
    coop_world_host(&world, &host);
    if (capture) {
        net_link_capture_attach(world.host_link, capture, 0);
    }
    for (int guest = 0; guest < 3; guest++) {
        coop_side_config_t side = {.identity = 301 + (uint64_t)guest, .player_key = 1 + (uint64_t)guest, .build_key = BUILD};
        coop_world_join(&world, guest, &side);
        if (capture) {
            net_link_capture_attach(world.guest_link[guest], capture, (uint8_t)(guest + 1));
        }
        coop_world_run(&world, 0.2);
    }
}

static uint64_t lane_sum(const uint64_t *bytes) { return bytes[0] + bytes[1] + bytes[2]; }

/* On a clean path every reliable byte one side sent is one the other received, and the state
   lane delivers at most what was sent. */
static void test_path_bytes_agree_between_the_two_ends(void) {
    seat_three_guests(NULL);
    uint8_t record[40] = {1};
    for (int i = 0; i < 20; i++) {
        TEST_ASSERT_EQUAL(COOP_SEND_OK, coop_session_send_record(world.host, 1, record, sizeof(record)));
        coop_world_step(&world);
    }
    coop_world_run(&world, 0.5);
    static coop_session_stats_t host, guest;
    coop_session_stats(world.host, &host);
    coop_session_stats(world.guest[0], &guest);
    TEST_ASSERT_TRUE(host.host && host.seat == COOP_SEAT_HOST);
    TEST_ASSERT_TRUE(!guest.host && guest.seat == 1);
    TEST_ASSERT_TRUE(host.path[1] && host.path[2] && host.path[3] && !host.path[0]);
    TEST_ASSERT_TRUE(guest.path[0] && !guest.path[1]);
    const coop_seat_stats_t *h = &host.seats[1], *g = &guest.seats[0];
    TEST_ASSERT_EQUAL_UINT64(h->sent_bytes[COOP_LANE_RECORDS], g->received_bytes[COOP_LANE_RECORDS]);
    TEST_ASSERT_TRUE(h->sent_bytes[COOP_LANE_RECORDS] >= 20 * sizeof(record));
    TEST_ASSERT_TRUE(g->received_bytes[COOP_LANE_STATE] <= h->sent_bytes[COOP_LANE_STATE]);
    TEST_ASSERT_TRUE(h->received_bytes[COOP_LANE_STATE] <= g->sent_bytes[COOP_LANE_STATE]);
    TEST_ASSERT_TRUE(h->received_bytes[COOP_LANE_STATE] > 0);
    char text[2048];
    uint32_t n = coop_session_stats_format(text, sizeof(text), &host, NULL, 0.0);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(text), n);
    static const char *const fields[] = {"net host", "g1 rtt", "g2 rtt", "g3 rtt", "loss", "queue rel", "unrel", "g1 up", "g1 down",
                                         "state",    "rec",    "base",   "packets sent", "recv", "stale"};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, fields[i]), fields[i]);
    }
    /* Compact: a line a path, every field on it; rates against an earlier sample. */
    static coop_session_stats_t earlier;
    earlier = host;
    coop_world_run(&world, 1.0);
    coop_session_stats(world.host, &host);
    n = coop_session_stats_format_compact(text, sizeof(text), &host, &earlier, 1.0);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(text), n);
    static const char *const compact[] = {"g1 ", "g2 ", "g3 ", " ms", "%", "dn ", " up ", "KB/s", " q "};
    for (size_t i = 0; i < sizeof(compact) / sizeof(compact[0]); i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, compact[i]), compact[i]);
    }
    uint32_t lines = 0;
    for (const char *p = text; *p; p++) {
        lines += *p == '\n';
    }
    TEST_ASSERT_EQUAL_UINT32(3, lines);
    coop_world_close(&world);
}

/* The capture's report counts what the sessions counted: the host's upload holds every path's
   sending and each guest's download its path's receiving; the mean is the bytes over the span. */
static void test_capture_report_matches_the_sessions(void) {
    net_link_capture_t *capture = net_link_capture_open(CAPTURE_FILE, 0);
    TEST_ASSERT_NOT_NULL(capture);
    net_link_capture_set_time(capture, 1.0);
    seat_three_guests(capture);
    for (int i = 1; i <= 180; i++) {
        net_link_capture_set_time(capture, 1.0 + i * world.dt);
        coop_world_step(&world);
    }
    static coop_session_stats_t host, guest[3];
    coop_session_stats(world.host, &host);
    for (int g = 0; g < 3; g++) {
        coop_session_stats(world.guest[g], &guest[g]);
    }
    coop_world_close(&world);
    net_link_capture_close(capture);

    static coop_capture_report_t report;
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_FALSE(report.cut);
    TEST_ASSERT_EQUAL_UINT32(0, report.refused);
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        uint64_t sessions = 0;
        for (int seat = 1; seat <= 3; seat++) {
            sessions += host.seats[seat].sent_bytes[lane];
        }
        /* The capture also holds the handshake, sent before a seat counts. */
        TEST_ASSERT_TRUE(report.up[0].bytes[lane] >= sessions);
    }
    for (int tag = 0; tag < 4; tag++) {
        TEST_ASSERT_TRUE(report.seen[tag]);
        for (int dir = 0; dir < 2; dir++) {
            const coop_capture_flow_t *f = dir == 0 ? &report.up[tag] : &report.down[tag];
            double span = report.last_s - report.first_s;
            double all = (double)lane_sum(f->bytes);
            TEST_ASSERT_TRUE(span > 0.0);
            TEST_ASSERT_TRUE(fabs(all / span - f->mean_bytes_per_s) <= 1e-6 * all + 1e-9);
            for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
                TEST_ASSERT_TRUE(f->worst_lane_bytes_per_s[lane] <= f->worst_bytes_per_s + 1e-9);
            }
        }
    }
    for (int g = 0; g < 3; g++) {
        TEST_ASSERT_TRUE(report.down[g + 1].bytes[COOP_LANE_STATE] >= guest[g].seats[0].received_bytes[COOP_LANE_STATE]);
    }
    char text[4096];
    coop_capture_report_format(text, sizeof(text), &report);
    static const char *const fields[] = {"capture", "window", "records", "refused", "host up", "host down", "g1 up",
                                         "g3 down", "mean",   "worst",   "state",   "rec",     "base"};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, fields[i]), fields[i]);
    }
}

/* A capture is untrusted: a tag past the seats is refused and counted, a damaged tail cuts the
   read short, and a file that is not a capture is refused whole. */
static void test_capture_report_refuses_what_it_cannot_trust(void) {
    net_link_capture_t *capture = net_link_capture_open(CAPTURE_FILE, 0);
    TEST_ASSERT_NOT_NULL(capture);
    seat_three_guests(NULL);
    net_link_capture_attach(world.guest_link[0], capture, COOP_SEATS_MAX + 1);
    net_link_capture_set_time(capture, 1.0);
    coop_world_run(&world, 0.2);
    coop_world_close(&world);
    net_link_capture_close(capture);
    static coop_capture_report_t report;
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_TRUE(report.refused > 0);
    TEST_ASSERT_EQUAL_UINT32(0, report.records);

    const uint8_t junk[7] = {1, 2, 3, 4, 5, 6, 7};
    FILE *f = fopen(CAPTURE_FILE, "ab");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(sizeof(junk), fwrite(junk, 1, sizeof(junk), f));
    fclose(f);
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_TRUE(report.cut);

    f = fopen(CAPTURE_FILE, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(sizeof(junk), fwrite(junk, 1, sizeof(junk), f));
    fclose(f);
    TEST_ASSERT_FALSE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_FALSE(coop_capture_report_read(NULL, 1.0, &report));
    remove(CAPTURE_FILE);
}

/* A capture written by hand, as a foreign machine might: header, then records of time (us),
   identity, size, tag, direction, lane, reliable. */
typedef struct raw_record {
    uint64_t time_us;
    uint32_t size;
    uint8_t tag, direction, lane;
} raw_record_t;

static void write_le(FILE *f, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; i++) {
        fputc((int)((v >> (8 * i)) & 0xFFu), f);
    }
}

static void write_capture(const raw_record_t *records, int count) {
    FILE *f = fopen(CAPTURE_FILE, "wb");
    TEST_ASSERT_NOT_NULL(f);
    fwrite("NLCP", 1, 4, f);
    write_le(f, NET_LINK_CAPTURE_VERSION, 2);
    write_le(f, 0, 2);
    for (int i = 0; i < count; i++) {
        write_le(f, records[i].time_us, 8);
        write_le(f, 7, 8);
        write_le(f, records[i].size, 4);
        fputc(records[i].tag, f);
        fputc(records[i].direction, f);
        fputc(records[i].lane, f);
        fputc(0, f);
    }
    fclose(f);
}

/* Windows outside the documented range are refused whole, and a record whose window number a
   double cannot hold exactly is refused and counted: no undefined conversion, no infinite rate. */
static void test_capture_report_bounds_its_window_arithmetic(void) {
    const raw_record_t near[] = {{1000000, 100, 0, 0, 0}, {2000000, 100, 0, 0, 0}};
    write_capture(near, 2);
    static coop_capture_report_t report;
    TEST_ASSERT_FALSE(coop_capture_report_read(CAPTURE_FILE, 1e-20, &report));
    TEST_ASSERT_FALSE(coop_capture_report_read(CAPTURE_FILE, 1e5, &report));
    TEST_ASSERT_FALSE(coop_capture_report_read(CAPTURE_FILE, (double)NAN, &report));
    const raw_record_t far[] = {{1000000, 100, 0, 0, 0}, {UINT64_MAX / 2, 100, 0, 0, 0}};
    write_capture(far, 2);
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 0.001, &report));
    TEST_ASSERT_EQUAL_UINT64(1, report.records);
    TEST_ASSERT_EQUAL_UINT64(1, report.refused);
    TEST_ASSERT_TRUE(isfinite(report.up[0].worst_bytes_per_s) && isfinite(report.up[0].mean_bytes_per_s));
    TEST_ASSERT_EQUAL(8, sizeof(report.records)); /* counters a long capture cannot wrap */
    TEST_ASSERT_EQUAL(8, sizeof(report.refused));
    remove(CAPTURE_FILE);
}

/* A lane past the session's own is an extra lane, counted like the others; a time going back
   breaks the link's own format and cuts the read. */
static void test_capture_report_counts_an_extra_lane_and_cuts_at_a_backward_time(void) {
    const raw_record_t lane[] = {{1000000, 100, 0, 0, 0}, {1100000, 100, 0, 0, 5}, {1200000, 100, 1, 1, 1}};
    write_capture(lane, 3);
    static coop_capture_report_t report;
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_FALSE(report.cut);
    TEST_ASSERT_EQUAL_UINT64(0, report.refused);
    TEST_ASSERT_EQUAL_UINT64(3, report.records);
    TEST_ASSERT_EQUAL_UINT64(100, report.up[0].bytes[5]);
    TEST_ASSERT_TRUE(report.seen[1]);
    const raw_record_t back[] = {{2000000, 100, 0, 0, 0}, {1000000, 100, 0, 0, 0}, {3000000, 100, 0, 0, 0}};
    write_capture(back, 3);
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_TRUE(report.cut);
    TEST_ASSERT_EQUAL_UINT64(1, report.records);
    remove(CAPTURE_FILE);
}

/* Windows fall on the stamps' whole microseconds: a millisecond apart is the next 1 ms window, a
   record a microsecond short of a boundary stays in its window, one exactly on it opens the next. */
static void test_capture_report_places_windows_on_whole_microseconds(void) {
    static coop_capture_report_t report;
    const raw_record_t apart[] = {{1000000, 100, 0, 0, 0}, {1001000, 100, 0, 0, 0}};
    write_capture(apart, 2);
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 0.001, &report));
    TEST_ASSERT_EQUAL_UINT64(2, report.records);
    TEST_ASSERT_TRUE_MESSAGE(report.up[0].worst_bytes_per_s == 100000.0, "two windows of 100 B each");
    const raw_record_t edge[] = {{1000000, 100, 0, 0, 0}, {1000999, 100, 0, 0, 0}, {1001000, 100, 0, 0, 0}};
    write_capture(edge, 3);
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 0.001, &report));
    TEST_ASSERT_TRUE_MESSAGE(report.up[0].worst_bytes_per_s == 200000.0, "the boundary's record opens the next window");
    remove(CAPTURE_FILE);
}

/* Every lane prints its bytes and its mean beside its worst window. */
static void test_capture_report_prints_each_lanes_bytes_and_mean(void) {
    const raw_record_t r[] = {{1000000, 300, 0, 0, 0}, {1500000, 200, 0, 0, 1}};
    write_capture(r, 2);
    static coop_capture_report_t report;
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    char text[4096];
    coop_capture_report_format(text, sizeof(text), &report);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "state 300 B mean"), text);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "rec 200 B mean"), text);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "KB/s"), text);
    remove(CAPTURE_FILE);
}

/* The mean is the recording's, whatever window the peak is read over; one instant has no rate. */
static void test_capture_report_mean_does_not_depend_on_the_window(void) {
    const raw_record_t r[] = {{1000000, 300, 0, 0, 0}, {1400000, 100, 0, 0, 1}, {3000000, 200, 0, 0, 0}};
    write_capture(r, 3);
    static coop_capture_report_t report;
    const double windows[] = {0.001, 0.25, 1.0, 5.0, 60.0};
    double mean = -1.0, lane_mean = -1.0;
    for (size_t i = 0; i < sizeof(windows) / sizeof(windows[0]); i++) {
        TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, windows[i], &report));
        if (i == 0) {
            mean = report.up[0].mean_bytes_per_s;
            lane_mean = report.up[0].mean_lane_bytes_per_s[COOP_LANE_STATE];
            TEST_ASSERT_TRUE(mean > 0.0 && lane_mean > 0.0 && lane_mean < mean);
        }
        TEST_ASSERT_TRUE(fabs(report.up[0].mean_bytes_per_s - mean) <= 1e-9 * mean);
        TEST_ASSERT_TRUE(fabs(report.up[0].mean_lane_bytes_per_s[COOP_LANE_STATE] - lane_mean) <= 1e-9 * lane_mean);
    }
    const raw_record_t one[] = {{1000000, 300, 0, 0, 0}};
    write_capture(one, 1);
    TEST_ASSERT_TRUE(coop_capture_report_read(CAPTURE_FILE, 1.0, &report));
    TEST_ASSERT_TRUE(report.up[0].mean_bytes_per_s == 0.0);
    remove(CAPTURE_FILE);
}

static coop_session_stats_t one_path(float loss, float rtt_ms) {
    coop_session_stats_t s = {0};
    s.host = true;
    s.path[1] = true;
    s.seats[1].loss = loss;
    s.seats[1].rtt_ms = rtt_ms;
    s.seats[1].rtt_jitter_ms = -1.0F;
    return s;
}

/* Unknown values are negative (and a broken one may not be a number): they print as "-", never
   as -100 % or a negative round trip. */
static void test_unknown_values_print_as_a_dash(void) {
    char text[1024];
    coop_session_stats_t s = one_path(-1.0F, -1.0F);
    coop_session_stats_format(text, sizeof(text), &s, NULL, 0.0);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "-100"), text);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "loss -"), text);
    coop_session_stats_format_compact(text, sizeof(text), &s, NULL, 0.0);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "-100"), text);
    s = one_path(NAN, INFINITY);
    coop_session_stats_format(text, sizeof(text), &s, NULL, 0.0);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "nan"), text);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "inf"), text);
    coop_session_stats_format_compact(text, sizeof(text), &s, NULL, 0.0);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "nan"), text);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "inf"), text);
}

/* No rate over an interval that is not a positive finite number, and no total that wraps. */
static void test_rates_need_a_real_interval_and_totals_never_wrap(void) {
    char text[1024];
    coop_session_stats_t before = one_path(0.0F, 10.0F), now = before;
    now.seats[1].sent_bytes[0] = 1000;
    coop_session_stats_format(text, sizeof(text), &now, &before, (double)INFINITY);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "KB/s"), text);
    coop_session_stats_format_compact(text, sizeof(text), &now, &before, (double)NAN);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "KB/s"), text);
    now.seats[1].sent_bytes[0] = UINT64_MAX;
    now.seats[1].sent_bytes[1] = 1;
    coop_session_stats_format(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "up total 18446744073709551615 B"), text);
    coop_session_stats_format_compact(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "up 18446744073709551615 B"), text);
}

/* A positive finite interval can still make a rate overflow (a subnormal one), and a share
   past any real loss can overflow a float's percent: both print as something finite. */
static void test_a_rate_or_share_that_overflows_prints_finite(void) {
    char text[1024];
    coop_session_stats_t before = one_path(1e38F, 10.0F), now = before;
    now.seats[1].sent_bytes[0] = 1000;
    coop_session_stats_format(text, sizeof(text), &now, &before, 1e-310);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "inf"), text);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "up total"), text);
    coop_session_stats_format_compact(text, sizeof(text), &now, &before, 1e-310);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "inf"), text);
}

/* The pace and the flood show where a path has them, and nothing is added where it has none. */
static void test_the_overlay_shows_the_pace_and_the_flood(void) {
    coop_session_stats_t now;
    memset(&now, 0, sizeof(now));
    now.host = true;
    now.seat = COOP_SEAT_HOST;
    now.path[1] = true;
    now.seats[1].rtt_ms = 40.0F;
    now.seats[1].state_flooded = 7;
    now.seats[1].pace_interval = 2;
    now.seats[1].pace_budget = 700;
    char text[1024];
    coop_session_stats_format(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NOT_NULL(strstr(text, "flooded 7"));
    TEST_ASSERT_NOT_NULL(strstr(text, "pace every 2 ticks budget 700 B"));
    coop_session_stats_format_compact(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NOT_NULL(strstr(text, "1/2"));
    now.seats[1].pace_interval = 1;
    coop_session_stats_format_compact(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NULL(strstr(text, "1/"));
    now.seats[1].pace_interval = 0;
    coop_session_stats_format(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NULL(strstr(text, "pace"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_rate_or_share_that_overflows_prints_finite);
    RUN_TEST(test_bytes_that_overtake_the_welcome_still_count);
    RUN_TEST(test_path_bytes_agree_between_the_two_ends);
    RUN_TEST(test_capture_report_matches_the_sessions);
    RUN_TEST(test_capture_report_refuses_what_it_cannot_trust);
    RUN_TEST(test_capture_report_bounds_its_window_arithmetic);
    RUN_TEST(test_capture_report_counts_an_extra_lane_and_cuts_at_a_backward_time);
    RUN_TEST(test_capture_report_places_windows_on_whole_microseconds);
    RUN_TEST(test_capture_report_prints_each_lanes_bytes_and_mean);
    RUN_TEST(test_capture_report_mean_does_not_depend_on_the_window);
    RUN_TEST(test_unknown_values_print_as_a_dash);
    RUN_TEST(test_rates_need_a_real_interval_and_totals_never_wrap);
    RUN_TEST(test_the_overlay_shows_the_pace_and_the_flood);
    return UNITY_END();
}
