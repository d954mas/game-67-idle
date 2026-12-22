#include "features/coop_net/coop_rate.h"
#include "features/net_link/net_link.h"
#include "features/net_link/net_link_sim.h"
#include "unity.h"

#include <math.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

enum { GUESTS = 7, HZ = 30, PACKET = 400 };
static const coop_rate_config_t LIMITS = {.min_bytes_per_s = 8000, .max_bytes_per_s = 256000};

/* A host that offers each guest the same bytes every tick over the simulated network, whose
   narrow places it cannot see, and the rate each path is given. */
typedef struct room {
    net_link_sim_t *sim;
    net_link_t *host, *guest[GUESTS];
    net_link_peer_t peer[GUESTS], back[GUESTS];
    coop_rate_t rate[GUESTS];
    uint64_t handed[GUESTS];
    uint32_t sent[GUESTS], arrived[GUESTS], lost[GUESTS];
    uint32_t tick;
    double received, worst_ping_ms; /* since the last mark */
} room_t;

static void step(room_t *r, uint32_t packets) {
    for (uint32_t g = 0; g < GUESTS; g++) {
        uint8_t bytes[PACKET] = {1};
        for (uint32_t k = 0; r->peer[g] && k < packets; k++) {
            if (net_link_send(r->host, r->peer[g], 0, NET_LINK_SEND_UNRELIABLE, bytes, sizeof(bytes)) == NET_LINK_SEND_OK) {
                r->handed[g] += sizeof(bytes);
                r->sent[g]++;
            }
        }
        if (r->back[g]) {
            (void)net_link_send(r->guest[g], r->back[g], 0, NET_LINK_SEND_UNRELIABLE, bytes, 40);
        }
        net_link_flush(r->guest[g]);
    }
    net_link_flush(r->host);
    net_link_sim_advance(r->sim, 1.0 / (double)HZ);
    r->tick++;
    net_link_event_t events[64];
    for (uint32_t g = 0; g <= GUESTS; g++) {
        uint32_t n;
        while ((n = net_link_poll(g < GUESTS ? r->guest[g] : r->host, events, 64)) > 0) {
            for (uint32_t e = 0; e < n; e++) {
                if (events[e].type == NET_LINK_EVENT_CONNECTED && g < GUESTS) {
                    r->back[g] = events[e].peer;
                } else if (events[e].type == NET_LINK_EVENT_CONNECTED) {
                    r->peer[events[e].identity - 1] = events[e].peer;
                } else if (events[e].type == NET_LINK_EVENT_MESSAGE && g < GUESTS) {
                    r->arrived[g]++;
                    r->received += events[e].size;
                }
            }
        }
    }
    for (uint32_t g = 0; g < GUESTS; g++) {
        net_link_stats_t stats;
        if (!r->peer[g] || !net_link_stats(r->host, r->peer[g], &stats)) {
            continue;
        }
        /* What is still queued or on its way is not lost yet. */
        const uint32_t away = (uint32_t)(stats.pending_unreliable_bytes / PACKET) + 6U * packets;
        const uint32_t gone = r->sent[g] - r->arrived[g];
        r->lost[g] = gone > away + r->lost[g] ? gone - away : r->lost[g];
        const coop_rate_sample_t now = {.now_s = (double)r->tick / (double)HZ, .ping_ms = stats.ping_ms, .handed_bytes = r->handed[g],
                                        .queued_bytes = stats.pending_unreliable_bytes, .arrived = r->arrived[g],
                                        .lost = r->lost[g]};
        if (coop_rate_update(&r->rate[g], &LIMITS, &now)) {
            TEST_ASSERT_TRUE(net_link_set_rate(r->host, r->peer[g], coop_rate_bytes_per_s(&r->rate[g], &LIMITS)));
        }
        r->worst_ping_ms = fmax(r->worst_ping_ms, (double)stats.ping_ms);
    }
}

static void run(room_t *r, double seconds, uint32_t packets) {
    r->received = r->worst_ping_ms = 0.0;
    for (uint32_t n = 0; n < (uint32_t)(seconds * (double)HZ); n++) {
        step(r, packets);
    }
}

static net_link_conditions_t radio(void) {
    return (net_link_conditions_t){.delay_ms = 40, .jitter_ms = 25, .loss = 0.04F, .reorder = 0.02F, .reorder_ms = 60};
}

static void open_room(room_t *r) {
    memset(r, 0, sizeof(*r));
    const net_link_sim_config_t config = {.seed = 9, .max_guests = GUESTS, .lanes = {.count = 1}, .unreliable_queue_bytes = 32768};
    r->sim = net_link_sim_create(&config);
    r->host = net_link_sim_host(r->sim, 99, GUESTS);
    const net_link_conditions_t path = radio();
    for (uint32_t g = 0; g < GUESTS; g++) {
        r->guest[g] = net_link_sim_guest(r->sim, g + 1);
        net_link_sim_set_conditions(r->sim, r->guest[g], NET_LINK_SIM_TO_GUEST, &path);
        net_link_sim_set_conditions(r->sim, r->guest[g], NET_LINK_SIM_TO_HOST, &path);
    }
    run(r, 5.0, 1);
}

static uint32_t rate_of(const room_t *r, uint32_t g) { return coop_rate_bytes_per_s(&r->rate[g], &LIMITS); }

static void test_a_channel_with_room_is_never_held_back_by_a_radios_noise(void) {
    static room_t r;
    open_room(&r);
    for (int n = 0; n < 60; n++) {
        run(&r, 2.0, 3);
        for (uint32_t g = 0; g < GUESTS; g++) {
            TEST_ASSERT_EQUAL_UINT32(LIMITS.max_bytes_per_s, rate_of(&r, g));
        }
    }
    net_link_sim_destroy(r.sim);
}

static void narrow_uplink(uint32_t bytes_per_s, float queue_ms, uint32_t packets) {
    static room_t r;
    open_room(&r);
    net_link_sim_set_uplink(r.sim, bytes_per_s, queue_ms);
    run(&r, 8.0, packets);
    run(&r, 40.0, packets);
    /* 96 % of what goes through arrives. */
    const double used = r.received / 40.0 / 0.96 / (double)bytes_per_s;
    TEST_ASSERT_TRUE_MESSAGE(used > 0.65, "the channel stands empty");
    TEST_ASSERT_TRUE_MESSAGE(r.worst_ping_ms < 80.0 + 200.0, "the network's queue stands");
    double most = 0.0, least = 1e9;
    for (uint32_t g = 0; g < GUESTS; g++) {
        most = rate_of(&r, g) > most ? rate_of(&r, g) : most;
        least = rate_of(&r, g) < least ? rate_of(&r, g) : least;
    }
    TEST_ASSERT_TRUE_MESSAGE(most < 2.0 * least, "one guest took the channel");
    /* The channel frees: the rate comes back. */
    net_link_sim_set_uplink(r.sim, 0, 0);
    run(&r, 25.0, packets);
    for (uint32_t g = 0; g < GUESTS; g++) {
        TEST_ASSERT_TRUE_MESSAGE(rate_of(&r, g) > PACKET * packets * HZ, "a freed channel stays held back");
    }
    net_link_sim_destroy(r.sim);
}

static void test_a_shared_narrow_uplink_is_filled_without_standing_queues(void) { narrow_uplink(125000, 1000, 3); }
static void test_a_wider_uplink_under_a_heavier_load_too(void) { narrow_uplink(375000, 1000, 8); }
/* A router with hardly any queue answers with loss instead of delay. */
static void test_a_shallow_queue_shows_by_its_loss(void) {
    static room_t r;
    open_room(&r);
    net_link_sim_set_uplink(r.sim, 125000, 20);
    run(&r, 15.0, 3);
    run(&r, 30.0, 3);
    double offered = 0.0;
    for (uint32_t g = 0; g < GUESTS; g++) {
        offered += rate_of(&r, g);
    }
    /* Loss under the limit is put up with, and between two counts the rate still climbs. */
    TEST_ASSERT_TRUE_MESSAGE(offered < 1.25 * 125000 / (1.0 - COOP_RATE_LOSS_HIGH), "it keeps sending what the router drops");
    TEST_ASSERT_TRUE(r.received / 30.0 > 0.6 * 125000);
    net_link_sim_destroy(r.sim);
}

/* Losing a fifth of everything leaves too little to also send less. */
static void test_a_bad_radio_with_room_keeps_its_rate(void) {
    static room_t r;
    open_room(&r);
    net_link_conditions_t bad = radio();
    bad.loss = 0.2F;
    for (uint32_t g = 0; g < GUESTS; g++) {
        net_link_sim_set_conditions(r.sim, r.guest[g], NET_LINK_SIM_TO_GUEST, &bad);
    }
    run(&r, 15.0, 3);
    run(&r, 60.0, 3);
    const double offered = (double)(GUESTS * PACKET * 3 * HZ) * 60.0;
    TEST_ASSERT_TRUE_MESSAGE(r.received > 0.9 * 0.8 * offered, "loss that no cut can cure holds the rate down");
    net_link_sim_destroy(r.sim);
}

static void test_one_slow_guest_does_not_slow_the_others(void) {
    static room_t r;
    open_room(&r);
    net_link_conditions_t slow = radio();
    slow.bottleneck_bytes_per_s = 20000;
    slow.bottleneck_queue_ms = 1000;
    net_link_sim_set_conditions(r.sim, r.guest[2], NET_LINK_SIM_TO_GUEST, &slow);
    run(&r, 30.0, 3);
    for (uint32_t g = 0; g < GUESTS; g++) {
        if (g == 2) {
            TEST_ASSERT_TRUE(rate_of(&r, g) < 30000);
        } else {
            TEST_ASSERT_EQUAL_UINT32(LIMITS.max_bytes_per_s, rate_of(&r, g));
        }
    }
    net_link_sim_destroy(r.sim);
}

static void test_a_starved_path_keeps_the_least_and_a_new_player_starts_over(void) {
    static room_t r;
    open_room(&r);
    net_link_sim_set_uplink(r.sim, 20000, 500);
    run(&r, 20.0, 3);
    for (uint32_t g = 0; g < GUESTS; g++) {
        TEST_ASSERT_TRUE(rate_of(&r, g) >= LIMITS.min_bytes_per_s && rate_of(&r, g) < 2 * LIMITS.min_bytes_per_s);
    }
    coop_rate_reset(&r.rate[0]);
    TEST_ASSERT_EQUAL_UINT32(LIMITS.max_bytes_per_s, rate_of(&r, 0));
    net_link_sim_destroy(r.sim);
}

/* Voice and motion alone: far less than the channel carries, more than nothing. */
static void test_a_passing_hiccup_does_not_hold_a_quiet_room_down(void) {
    static room_t r;
    open_room(&r);
    net_link_sim_set_uplink(r.sim, 30000, 1000);
    run(&r, 6.0, 1);
    TEST_ASSERT_TRUE(rate_of(&r, 0) < 30000);
    net_link_sim_set_uplink(r.sim, 0, 0);
    run(&r, 20.0, 1);
    for (uint32_t g = 0; g < GUESTS; g++) {
        TEST_ASSERT_TRUE_MESSAGE(rate_of(&r, g) > 2 * PACKET * HZ, "talk alone never raises the rate");
    }
    net_link_sim_destroy(r.sim);
}

static void test_a_longer_route_is_not_a_queue_for_long(void) {
    static room_t r;
    open_room(&r);
    net_link_conditions_t far = radio();
    far.delay_ms += 100;
    net_link_sim_set_conditions(r.sim, r.guest[0], NET_LINK_SIM_TO_GUEST, &far);
    run(&r, 20.0, 3);
    TEST_ASSERT_TRUE(rate_of(&r, 0) > PACKET * 3 * HZ);
    net_link_sim_destroy(r.sim);
}

static void test_a_guest_that_froze_did_not_lose_the_channel(void) {
    coop_rate_t path;
    coop_rate_reset(&path);
    coop_rate_sample_t now = {.ping_ms = 50.0F};
    for (uint32_t n = 0; n < 300; n++) {
        now.now_s = (double)n / (double)HZ;
        now.handed_bytes += 10 * PACKET;
        if (n < 90 || n > 150) {
            now.arrived++;
        } else if (n == 150) {
            now.arrived += 33;
            now.lost += 27;
        }
        (void)coop_rate_update(&path, &LIMITS, &now);
        TEST_ASSERT_EQUAL_UINT32(LIMITS.max_bytes_per_s, coop_rate_bytes_per_s(&path, &LIMITS));
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_channel_with_room_is_never_held_back_by_a_radios_noise);
    RUN_TEST(test_a_shared_narrow_uplink_is_filled_without_standing_queues);
    RUN_TEST(test_a_wider_uplink_under_a_heavier_load_too);
    RUN_TEST(test_a_shallow_queue_shows_by_its_loss);
    RUN_TEST(test_a_bad_radio_with_room_keeps_its_rate);
    RUN_TEST(test_one_slow_guest_does_not_slow_the_others);
    RUN_TEST(test_a_starved_path_keeps_the_least_and_a_new_player_starts_over);
    RUN_TEST(test_a_passing_hiccup_does_not_hold_a_quiet_room_down);
    RUN_TEST(test_a_longer_route_is_not_a_queue_for_long);
    RUN_TEST(test_a_guest_that_froze_did_not_lose_the_channel);
    return UNITY_END();
}
