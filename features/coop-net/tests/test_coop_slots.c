#include "coop_slots.h"
#include "unity.h"

#include <stdint.h>

void setUp(void) {}
void tearDown(void) {}

static coop_slots_t slots;

#define GIVE_UP_S 2.0

static double clock_s;

static void fresh(void) {
    coop_slots_reset(&slots, GIVE_UP_S);
    clock_s = 0.0;
}

/* Ends a tick of `frame_s` seconds. */
static void tick_over(double frame_s) {
    clock_s += frame_s;
    coop_slots_end_tick(&slots, clock_s);
}

/* A path with `free` message slots this turn; each class tries it the way the session does: a
   record or a piece states its demand, lets a due heartbeat go first, then asks. */
static uint32_t free_slots;

static bool try_link(coop_slot_class_t which) {
    if (free_slots == 0) {
        coop_slots_full(&slots, which);
        return false;
    }
    free_slots--;
    coop_slots_took(&slots, which);
    return true;
}

static bool beat(void) { return coop_slots_ask(&slots, COOP_SLOT_HEARTBEAT) && try_link(COOP_SLOT_HEARTBEAT); }

static bool reliable_call(coop_slot_class_t which) {
    coop_slots_want(&slots, which);
    (void)beat();
    return coop_slots_ask(&slots, which) && try_link(which);
}

static bool state_call(void) { return coop_slots_ask(&slots, COOP_SLOT_STATE) && try_link(COOP_SLOT_STATE); }

static void test_the_session_goes_first_and_holds_the_rest(void) {
    fresh();
    coop_slots_due(&slots, COOP_SLOT_SESSION, true);
    coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, true);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_SESSION));
    for (int c = COOP_SLOT_HEARTBEAT; c < COOP_SLOT_CLASSES; c++) {
        TEST_ASSERT_FALSE(coop_slots_ask(&slots, (coop_slot_class_t)c));
    }
}

static void test_records_and_pieces_take_turns(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(reliable_call(COOP_SLOT_RECORD));
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_PIECE)); /* lost the slot: a live claim */
    free_slots = 1;
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    TEST_ASSERT_TRUE(reliable_call(COOP_SLOT_PIECE));
    free_slots = 1;
    TEST_ASSERT_TRUE(reliable_call(COOP_SLOT_RECORD));
}

static void test_the_state_yields_a_live_claim_one_turn(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* lost to the state */
    free_slots = 1;
    TEST_ASSERT_FALSE(state_call());
    TEST_ASSERT_TRUE(reliable_call(COOP_SLOT_RECORD));
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call()); /* yielded once, the record went: the state's turn */
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    free_slots = 1;
    TEST_ASSERT_FALSE(state_call());
    TEST_ASSERT_TRUE(reliable_call(COOP_SLOT_RECORD));
}

/* A state packet is a heartbeat: a due one holds back no state, and the state answers it. */
static void test_the_state_answers_a_due_heartbeat(void) {
    fresh();
    coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, true);
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_HEARTBEAT));
}

/* The game stops retrying: the state yields while the claim may still be retried, then goes. */
static void test_a_claim_not_retried_is_given_up(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_PIECE));
    tick_over(1.0);
    bool went = false;
    uint32_t ticks = 0;
    for (; ticks < 10 && !went; ticks++) {
        free_slots = 1;
        went = state_call();
        tick_over(1.0);
    }
    TEST_ASSERT_TRUE_MESSAGE(went, "a claim nobody retries held the state back for good");
    TEST_ASSERT_TRUE(ticks > 1); /* not given up the first tick it was not retried */
}

/* A claim left behind is given up by time at short frames, not after two of them; one retried
   every frame is kept at long frames, however long. */
static void test_a_claim_is_given_up_by_time_and_kept_by_ticks(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    tick_over(0.5);
    double held_s = 0.0;
    for (int frame = 0; frame < 100; frame++) {
        free_slots = 1;
        if (state_call()) {
            break;
        }
        tick_over(0.5);
        held_s += 0.5;
    }
    TEST_ASSERT_TRUE_MESSAGE(held_s >= GIVE_UP_S, "given up before its time");
    TEST_ASSERT_TRUE_MESSAGE(held_s <= GIVE_UP_S + 1.0, "a claim left behind held the state back");
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    bool went = false;
    for (int frame = 0; frame < 4 && !went; frame++) {
        free_slots = 1;
        went = reliable_call(COOP_SLOT_RECORD);
        tick_over(10.0);
        free_slots = 1;
        (void)state_call();
    }
    TEST_ASSERT_TRUE_MESSAGE(went, "a claim retried every long frame was given up");
}

/* A game that retries every second tick keeps its claim and gets its turn. */
static void test_a_claim_retried_every_second_tick_goes(void) {
    fresh();
    bool went = false;
    for (uint32_t tick = 0; tick < 20 && !went; tick++) {
        free_slots = 1;
        (void)state_call();
        if (tick % 2U == 1U) {
            went = reliable_call(COOP_SLOT_RECORD);
        }
        tick_over(1.0);
    }
    TEST_ASSERT_TRUE(went);
}

/* A claim refused on two turns yielded to it in a row is backpressure: it holds back neither the
   heartbeat nor the state, until it loses a slot to another class again. */
static void test_a_claim_refused_on_its_own_turn_is_spent(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    free_slots = 0;
    TEST_ASSERT_FALSE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* its turn: the slot may not have drained yet */
    TEST_ASSERT_FALSE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* its turn again, and still no room */
    coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, true);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_HEARTBEAT));
    coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, false);
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* no one took a slot meanwhile */
        TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_STATE));
    }
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* lost to the state: contention again */
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_STATE));
}

static void test_a_refusal_for_bytes_claims_nothing(void) {
    fresh();
    coop_slots_want(&slots, COOP_SLOT_RECORD);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_RECORD));
    coop_slots_drop(&slots, COOP_SLOT_RECORD);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_STATE));
    coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, true);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_HEARTBEAT));
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t draw(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}

/* One slot a frame and a record every frame. The heartbeat is due on every frame (frames a
   second or more apart) or on some of them (shorter frames); nothing here reads a clock, so the
   record and a heartbeat due frame after frame alternate whatever the spacing. */
static void test_records_and_due_heartbeats_alternate_whatever_the_frame_spacing(void) {
    for (int run = 0; run < 1000; run++) {
        fresh();
        const uint32_t due_one_in = 1U + draw() % 4U;
        uint32_t record_missed = 0, beat_missed = 0;
        for (int frame = 0; frame < 200; frame++) {
            free_slots = 1;
            const bool due = draw() % due_one_in == 0U;
            coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, due);
            const bool recorded = reliable_call(COOP_SLOT_RECORD);
            if (due) {
                (void)beat();
            }
            const bool beaten = due && !slots.due[COOP_SLOT_HEARTBEAT];
            tick_over(1.0);
            record_missed = recorded ? 0 : record_missed + 1;
            beat_missed = !due || beaten ? 0 : beat_missed + 1;
            TEST_ASSERT_TRUE_MESSAGE(record_missed <= 1, "the record missed two frames in a row");
            TEST_ASSERT_TRUE_MESSAGE(beat_missed <= 1, "a due heartbeat missed two frames in a row");
        }
    }
}

/* Random demands, callers in random order, and turns with no slot at all: a class that keeps
   asking goes within a few turns that had a slot. */
/* Random demands, callers in random order, ticks with no slot at all: a class that keeps asking
   goes within eight ticks that had a slot: the one it lost its claim on, then the heartbeat takes
   at most every second slot, the state every second of the rest, the other reliable class every
   second of what remains. */
static void test_no_class_starves(void) {
    uint32_t worst = 0;
    for (int run = 0; run < 1000; run++) {
        fresh();
        bool wants[COOP_SLOT_CLASSES] = {false};
        uint32_t waited[COOP_SLOT_CLASSES] = {0};
        for (int t = 0; t < 60; t++) {
            for (int c = COOP_SLOT_HEARTBEAT; c <= COOP_SLOT_PIECE; c++) {
                wants[c] = wants[c] || draw() % 3U == 0U;
            }
            wants[COOP_SLOT_STATE] = draw() % 2U == 0U;
            coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, wants[COOP_SLOT_HEARTBEAT]);
            free_slots = draw() % 4U == 0U ? 0U : 1U;
            const bool had_slot = free_slots > 0;
            coop_slot_class_t order[] = {COOP_SLOT_HEARTBEAT, COOP_SLOT_RECORD, COOP_SLOT_PIECE, COOP_SLOT_STATE};
            for (int i = 3; i > 0; i--) {
                const uint32_t j = draw() % (uint32_t)(i + 1);
                const coop_slot_class_t swap = order[i];
                order[i] = order[j];
                order[j] = swap;
            }
            bool went[COOP_SLOT_CLASSES] = {false};
            for (int i = 0; i < 4; i++) {
                const coop_slot_class_t c = order[i];
                if (!wants[c]) {
                    continue;
                }
                if (c == COOP_SLOT_HEARTBEAT) {
                    went[c] = beat();
                } else if (c == COOP_SLOT_STATE) {
                    went[c] = state_call();
                } else {
                    went[c] = reliable_call(c);
                }
            }
            tick_over(1.0);
            went[COOP_SLOT_HEARTBEAT] = wants[COOP_SLOT_HEARTBEAT] && !slots.due[COOP_SLOT_HEARTBEAT]; /* a record's or a piece's call may send it */
            for (int c = COOP_SLOT_HEARTBEAT; c <= COOP_SLOT_PIECE; c++) {
                if (went[c]) {
                    wants[c] = false;
                    waited[c] = 0;
                } else if (wants[c] && had_slot) {
                    waited[c]++;
                    worst = waited[c] > worst ? waited[c] : worst;
                }
            }
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(worst <= 8, "a waiting class was passed over too often");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_session_goes_first_and_holds_the_rest);
    RUN_TEST(test_records_and_pieces_take_turns);
    RUN_TEST(test_the_state_yields_a_live_claim_one_turn);
    RUN_TEST(test_a_claim_not_retried_is_given_up);
    RUN_TEST(test_a_claim_retried_every_second_tick_goes);
    RUN_TEST(test_the_state_answers_a_due_heartbeat);
    RUN_TEST(test_a_claim_is_given_up_by_time_and_kept_by_ticks);
    RUN_TEST(test_a_claim_refused_on_its_own_turn_is_spent);
    RUN_TEST(test_a_refusal_for_bytes_claims_nothing);
    RUN_TEST(test_records_and_due_heartbeats_alternate_whatever_the_frame_spacing);
    RUN_TEST(test_no_class_starves);
    return UNITY_END();
}
