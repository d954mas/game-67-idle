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
   sending and each guest's download its path's receiving; the worst window is never below the
   mean. */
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
            double span = report.last_s - report.first_s + report.window_s;
            double all = (double)lane_sum(f->bytes);
            TEST_ASSERT_TRUE(fabs(all / span - f->mean_bytes_per_s) <= 1e-6 * all + 1e-9);
            TEST_ASSERT_TRUE(f->worst_bytes_per_s + 1e-9 >= f->mean_bytes_per_s);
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

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_path_bytes_agree_between_the_two_ends);
    RUN_TEST(test_capture_report_matches_the_sessions);
    RUN_TEST(test_capture_report_refuses_what_it_cannot_trust);
    return UNITY_END();
}
