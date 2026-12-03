#include "features/coop_net/coop_pace.h"
#include "features/coop_net/coop_session.h"
#include "features/net_link/net_link_sim.h"
#include "unity.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define HZ 60U
#define BUDGET_MAX 1000U
#define BUDGET_MIN 120U
#define SEAT 1U

/* One path whose channel carries `capacity` bytes a second; what the sender hands it beyond
   that waits in the link's queue. */
typedef struct channel {
    coop_pace_t pace;
    coop_session_stats_t stats;
    double queue;
    double capacity;
    uint32_t tick;
    uint32_t ups, downs;
    uint32_t last_interval, last_budget;
} channel_t;

static void open_channel(channel_t *c, double capacity) {
    memset(c, 0, sizeof(*c));
    coop_pace_config_t config = {.tick_hz = HZ, .budget_max = BUDGET_MAX, .budget_min = BUDGET_MIN};
    TEST_ASSERT_TRUE(coop_pace_init(&c->pace, &config));
    c->stats.path[SEAT] = true;
    c->stats.seats[SEAT].rtt_ms = 50.0F;
    c->capacity = capacity;
    c->last_interval = 1;
    c->last_budget = BUDGET_MAX;
}

static void run(channel_t *c, double seconds) {
    for (uint32_t n = 0; n < (uint32_t)(seconds * HZ); n++, c->tick++) {
        double now = (double)c->tick / HZ;
        coop_pace_update(&c->pace, &c->stats, now);
        uint32_t interval = coop_pace_interval(&c->pace, SEAT), budget = coop_pace_budget(&c->pace, SEAT);
        bool slower = interval > c->last_interval || budget < c->last_budget;
        bool faster = interval < c->last_interval || budget > c->last_budget;
        c->downs += slower ? 1U : 0U;
        c->ups += faster ? 1U : 0U;
        c->last_interval = interval;
        c->last_budget = budget;
        double sent = coop_pace_due(&c->pace, SEAT, c->tick) ? (double)budget : 0.0;
        c->stats.seats[SEAT].sent_bytes[COOP_LANE_STATE] += (uint64_t)sent;
        c->queue += sent - c->capacity / HZ;
        c->queue = c->queue > 0.0 ? c->queue : 0.0;
        c->stats.seats[SEAT].unreliable_queued_bytes = (uint32_t)c->queue;
    }
}

static void test_a_channel_with_room_keeps_full_pace(void) {
    static channel_t c;
    open_channel(&c, 2.0 * BUDGET_MAX * HZ);
    run(&c, 20.0);
    TEST_ASSERT_EQUAL_UINT32(1, coop_pace_interval(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MAX, coop_pace_budget(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(0, c.downs);
}

static void test_a_narrow_channel_halves_the_rate_before_the_budget_and_its_queue_drains(void) {
    static channel_t c;
    /* Room for the full budget every other tick and a little more. */
    open_channel(&c, 0.6 * BUDGET_MAX * HZ);
    run(&c, 10.0);
    TEST_ASSERT_EQUAL_UINT32(2, coop_pace_interval(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MAX, coop_pace_budget(&c.pace, SEAT));
    TEST_ASSERT_TRUE(c.queue < 3.0 * BUDGET_MAX);
}

static void test_a_starved_channel_lowers_the_budget_to_its_floor_never_below(void) {
    static channel_t c;
    open_channel(&c, 0.1 * BUDGET_MAX * HZ);
    run(&c, 20.0);
    TEST_ASSERT_EQUAL_UINT32(2, coop_pace_interval(&c.pace, SEAT));
    TEST_ASSERT_TRUE(coop_pace_budget(&c.pace, SEAT) < BUDGET_MAX);
    TEST_ASSERT_TRUE(coop_pace_budget(&c.pace, SEAT) >= BUDGET_MIN);
    open_channel(&c, 1.0);
    run(&c, 20.0);
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MIN, coop_pace_budget(&c.pace, SEAT));
}

static void test_a_channel_that_frees_returns_to_full_pace(void) {
    static channel_t c;
    open_channel(&c, 0.3 * BUDGET_MAX * HZ);
    run(&c, 10.0);
    TEST_ASSERT_TRUE(coop_pace_budget(&c.pace, SEAT) < BUDGET_MAX);
    c.capacity = 4.0 * BUDGET_MAX * HZ;
    run(&c, 60.0);
    TEST_ASSERT_EQUAL_UINT32(1, coop_pace_interval(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MAX, coop_pace_budget(&c.pace, SEAT));
}

/* A channel just below full pace: each probe up fills the queue again. The probes grow rarer
   instead of swinging every few seconds. */
static void test_a_channel_at_the_edge_is_probed_ever_more_rarely(void) {
    static channel_t c;
    open_channel(&c, 0.9 * BUDGET_MAX * HZ);
    run(&c, 60.0);
    uint32_t ups_first = c.ups;
    c.ups = 0;
    run(&c, 120.0);
    TEST_ASSERT_TRUE(ups_first >= 1);
    TEST_ASSERT_TRUE_MESSAGE(c.ups * 120U <= (uint32_t)(120.0 / COOP_PACE_CLEAR_MAX_S + 1.0) * 120U, "the pace swings at the edge");
}

static void test_a_path_that_ends_starts_over_at_full_pace(void) {
    static channel_t c;
    open_channel(&c, 0.1 * BUDGET_MAX * HZ);
    run(&c, 10.0);
    TEST_ASSERT_EQUAL_UINT32(2, coop_pace_idle_ticks(&c.pace));
    c.stats.path[SEAT] = false;
    coop_pace_update(&c.pace, &c.stats, 100.0);
    TEST_ASSERT_EQUAL_UINT32(1, coop_pace_interval(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MAX, coop_pace_budget(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(1, coop_pace_idle_ticks(&c.pace));
}

static void test_configs_out_of_range_are_refused(void) {
    coop_pace_t pace;
    TEST_ASSERT_FALSE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 0, .budget_max = 10, .budget_min = 1}));
    TEST_ASSERT_FALSE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 10, .budget_min = 11}));
    TEST_ASSERT_FALSE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 10, .budget_min = 0}));
    TEST_ASSERT_FALSE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 10, .budget_min = 1, .interval_max = 17}));
    TEST_ASSERT_TRUE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 10, .budget_min = 1}));
}

/* A host session on a simulated link, only for what the stall rate reads of it. */
static net_link_sim_t *rate_sim;
static net_link_t *rate_link;
static coop_session_t *rate_session(uint32_t max_reliable_bytes) {
    net_link_sim_config_t config = {.max_guests = 1, .lanes = coop_session_lanes(), .max_reliable_bytes = max_reliable_bytes};
    rate_sim = net_link_sim_create(&config);
    TEST_ASSERT_NOT_NULL(rate_sim);
    rate_link = net_link_sim_host(rate_sim, 1, 1);
    TEST_ASSERT_NOT_NULL(rate_link);
    coop_session_t *session = coop_session_host(&(coop_session_config_t){.link = rate_link, .seats = 2, .tick_hz = 60});
    TEST_ASSERT_NOT_NULL(session);
    return session;
}
static void rate_session_end(coop_session_t *session) {
    coop_session_destroy(session);
    net_link_destroy(rate_link);
    net_link_sim_destroy(rate_sim);
}

/* The state lane at the slowest pace carries the paced packet and the heartbeats the clock adds
   inside a long cycle; the path must cover that at the state's weighted share. */
static void test_the_stall_rate_covers_the_heartbeats_inside_a_slow_pace(void) {
    coop_session_t *session = rate_session(284);
    coop_pace_t pace;
    TEST_ASSERT_TRUE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 1, .budget_max = 480, .budget_min = 480, .interval_max = 16}));
    const uint32_t share = COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS;
    /* One 16 s cycle: the paced packet and fifteen empty 19-byte heartbeats. */
    const uint32_t with_beats = (480U + 19U + 15U * 19U) * share / 16U;
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(with_beats, coop_session_stall_rate_min(session, &pace));
    coop_pace_t fast;
    TEST_ASSERT_TRUE(coop_pace_init(&fast, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 980, .budget_min = 64}));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(coop_session_stall_rate_min(session, &pace), coop_session_stall_rate_min(session, &fast));
    rate_session_end(session);
}

/* What the queue cap admits carries one old acknowledgement: it must drain within a heartbeat at
   the state's share, whatever the pace. */
static void test_the_stall_rate_drains_the_admitted_state_queue_within_a_heartbeat(void) {
    coop_session_t *session = rate_session(284);
    coop_pace_t pace;
    TEST_ASSERT_TRUE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = 980, .budget_min = 64, .interval_max = 16}));
    const uint32_t share = COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS;
    const uint32_t held = coop_session_state_queue_max(session) + net_link_max_unreliable(rate_link);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(held * share / COOP_LANE_WEIGHT_STATE, coop_session_stall_rate_min(session, &pace));
    rate_session_end(session);
}

static void test_the_stall_rate_saturates_instead_of_wrapping(void) {
    coop_pace_t pace;
    TEST_ASSERT_TRUE(coop_pace_init(&pace, &(coop_pace_config_t){.tick_hz = 60, .budget_max = UINT32_MAX, .budget_min = UINT32_MAX, .interval_max = 2}));
    coop_session_t *session = rate_session(0);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, coop_session_stall_rate_min(session, &pace));
    TEST_ASSERT_EQUAL_UINT32(0, coop_session_stall_rate_min(session, NULL));
    TEST_ASSERT_EQUAL_UINT32(0, coop_session_stall_rate_min(NULL, &pace));
    rate_session_end(session);
}

/* A channel just under a step's rate fills the queue slowly after each probe, later than the
   clear time: every probe that fails still doubles it, so the swings die out. */
static void test_a_channel_just_under_a_step_is_probed_ever_more_rarely(void) {
    static channel_t c;
    open_channel(&c, 0.98 * BUDGET_MAX * HZ);
    run(&c, 60.0);
    c.ups = 0;
    run(&c, 240.0);
    TEST_ASSERT_TRUE_MESSAGE(c.ups <= (uint32_t)(240.0 / COOP_PACE_CLEAR_MAX_S) + 1U, "the pace swings just under a step");
}

/* Time may start anywhere, below zero too: the pace still steps down and back. */
static void test_a_clock_below_zero_paces_as_any_other(void) {
    static channel_t c;
    open_channel(&c, 0.1 * BUDGET_MAX * HZ);
    c.tick = 0;
    for (uint32_t n = 0; n < 10U * HZ; n++, c.tick++) {
        coop_pace_update(&c.pace, &c.stats, -1000.0 + (double)c.tick / HZ);
        double sent = coop_pace_due(&c.pace, SEAT, c.tick) ? (double)coop_pace_budget(&c.pace, SEAT) : 0.0;
        c.stats.seats[SEAT].sent_bytes[COOP_LANE_STATE] += (uint64_t)sent;
        c.queue = c.queue + sent - c.capacity / HZ > 0.0 ? c.queue + sent - c.capacity / HZ : 0.0;
        c.stats.seats[SEAT].unreliable_queued_bytes = (uint32_t)c.queue;
    }
    TEST_ASSERT_EQUAL_UINT32(2, coop_pace_interval(&c.pace, SEAT));
    c.capacity = 4.0 * BUDGET_MAX * HZ;
    for (uint32_t n = 0; n < 60U * HZ; n++, c.tick++) {
        coop_pace_update(&c.pace, &c.stats, -1000.0 + (double)c.tick / HZ);
        double sent = coop_pace_due(&c.pace, SEAT, c.tick) ? (double)coop_pace_budget(&c.pace, SEAT) : 0.0;
        c.stats.seats[SEAT].sent_bytes[COOP_LANE_STATE] += (uint64_t)sent;
        c.queue = c.queue + sent - c.capacity / HZ > 0.0 ? c.queue + sent - c.capacity / HZ : 0.0;
        c.stats.seats[SEAT].unreliable_queued_bytes = (uint32_t)c.queue;
    }
    TEST_ASSERT_EQUAL_UINT32(1, coop_pace_interval(&c.pace, SEAT));
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MAX, coop_pace_budget(&c.pace, SEAT));
}

/* A probe whose queue touched the band between clear and full for a tick, then stayed clear for
   a whole clear time, held: it ends, and later congestion does not count against it. */
static void test_a_probe_holds_after_a_brief_band(void) {
    static channel_t c;
    open_channel(&c, 0.1 * BUDGET_MAX * HZ);
    run(&c, 10.0); /* stepped down */
    c.capacity = 4.0 * BUDGET_MAX * HZ;
    while (!c.pace.path[SEAT].probing) {
        run(&c, 1.0 / HZ);
    }
    c.pace.path[SEAT].clear_s = 8.0;
    TEST_ASSERT_TRUE(c.pace.path[SEAT].probing);
    /* Two ticks of queue at one look: the band between clear and full. */
    c.stats.seats[SEAT].unreliable_queued_bytes = (uint32_t)(2.0 * c.pace.path[SEAT].bytes_per_s / HZ);
    run(&c, 1.0 / HZ);
    run(&c, 8.5);
    /* Held: the clear time neither doubled nor shrank. */
    TEST_ASSERT_TRUE_MESSAGE(c.pace.path[SEAT].clear_s == 8.0, "a held probe changed the clear time");
}

/* 99.5 % of a step's rate: the queue grows so slowly after a probe that it stays below one tick
   for seconds. A growing queue is no hold, so the probe still fails when it fills, and the
   swings die out. */
static void test_a_channel_a_hair_under_a_step_is_probed_ever_more_rarely(void) {
    static channel_t c;
    open_channel(&c, 0.995 * BUDGET_MAX * HZ);
    run(&c, 60.0);
    c.ups = 0;
    run(&c, 240.0);
    TEST_ASSERT_TRUE_MESSAGE(c.ups <= (uint32_t)(240.0 / COOP_PACE_CLEAR_MAX_S) + 1U, "the pace swings a hair under a step");
}

/* 99.8 % of a step's rate: each probe fills the queue long after its clear time. That still
   counts against it, so the clear time keeps growing over the cycles. */
static void test_a_channel_at_99_8_percent_backs_off_further_each_cycle(void) {
    static channel_t c;
    open_channel(&c, 0.998 * BUDGET_MAX * HZ);
    run(&c, 120.0);
    double early = c.pace.path[SEAT].clear_s;
    run(&c, 600.0);
    double late = c.pace.path[SEAT].clear_s;
    TEST_ASSERT_TRUE_MESSAGE(late > early || late == COOP_PACE_CLEAR_MAX_S, "the clear time did not grow");
    TEST_ASSERT_TRUE(late >= 8.0);
}

/* Back at full pace after a probe, then a long clean stretch: the channel forgets the probe with
   its backoff, so the next saturation, however much later, doubles nothing. */
static void test_a_long_clean_stretch_forgets_the_last_probe(void) {
    static channel_t c;
    open_channel(&c, 0.3 * BUDGET_MAX * HZ);
    run(&c, 10.0);
    c.capacity = 4.0 * BUDGET_MAX * HZ;
    run(&c, 60.0);
    TEST_ASSERT_EQUAL_UINT32(BUDGET_MAX, coop_pace_budget(&c.pace, SEAT));
    run(&c, COOP_PACE_CLEAR_MAX_S + 5.0);
    TEST_ASSERT_TRUE(c.pace.path[SEAT].clear_s == COOP_PACE_CLEAR_MIN_S);
    c.capacity = 0.3 * BUDGET_MAX * HZ;
    run(&c, 0.5);
    TEST_ASSERT_TRUE_MESSAGE(c.pace.path[SEAT].clear_s == COOP_PACE_CLEAR_MIN_S, "a probe long past doubled the clear time");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_channel_with_room_keeps_full_pace);
    RUN_TEST(test_a_narrow_channel_halves_the_rate_before_the_budget_and_its_queue_drains);
    RUN_TEST(test_a_starved_channel_lowers_the_budget_to_its_floor_never_below);
    RUN_TEST(test_a_channel_that_frees_returns_to_full_pace);
    RUN_TEST(test_a_channel_at_the_edge_is_probed_ever_more_rarely);
    RUN_TEST(test_a_path_that_ends_starts_over_at_full_pace);
    RUN_TEST(test_configs_out_of_range_are_refused);
    RUN_TEST(test_a_channel_just_under_a_step_is_probed_ever_more_rarely);
    RUN_TEST(test_a_clock_below_zero_paces_as_any_other);
    RUN_TEST(test_a_probe_holds_after_a_brief_band);
    RUN_TEST(test_a_channel_a_hair_under_a_step_is_probed_ever_more_rarely);
    RUN_TEST(test_a_channel_at_99_8_percent_backs_off_further_each_cycle);
    RUN_TEST(test_the_stall_rate_covers_the_heartbeats_inside_a_slow_pace);
    RUN_TEST(test_the_stall_rate_drains_the_admitted_state_queue_within_a_heartbeat);
    RUN_TEST(test_the_stall_rate_saturates_instead_of_wrapping);
    RUN_TEST(test_a_long_clean_stretch_forgets_the_last_probe);
    return UNITY_END();
}
