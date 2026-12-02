#include "coop_slots.h"
#include "unity.h"

#include <stdint.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define GIVE_UP_S 2.0

static coop_slots_t slots;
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

/* A path with `free_slots` message slots this turn; each class tries it the way the session
   does: a record or a piece states its demand, lets a due heartbeat go on the state's turn, then
   asks. */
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

static bool beat(void) { return slots.beat_due && coop_slots_ask(&slots, COOP_SLOT_STATE) && try_link(COOP_SLOT_STATE); }

static bool reliable_call(coop_slot_class_t which) {
    coop_slots_want(&slots, which);
    (void)beat();
    return coop_slots_ask(&slots, which) && try_link(which);
}

static bool state_call(void) { return coop_slots_ask(&slots, COOP_SLOT_STATE) && try_link(COOP_SLOT_STATE); }

static void test_the_session_goes_first_and_holds_the_rest(void) {
    fresh();
    coop_slots_due(&slots, COOP_SLOT_SESSION, true);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_SESSION));
    for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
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

/* One slot a tick and all three asking every tick, in any fixed order: each goes every third tick. */
static void test_state_records_and_pieces_rotate_whatever_the_call_order(void) {
    static const coop_slot_class_t orders[][3] = {
        {COOP_SLOT_RECORD, COOP_SLOT_PIECE, COOP_SLOT_STATE},
        {COOP_SLOT_STATE, COOP_SLOT_RECORD, COOP_SLOT_PIECE},
        {COOP_SLOT_PIECE, COOP_SLOT_STATE, COOP_SLOT_RECORD},
    };
    for (unsigned o = 0; o < sizeof(orders) / sizeof(orders[0]); o++) {
        fresh();
        uint32_t since[COOP_SLOT_CLASSES] = {0};
        for (int tick = 0; tick < 60; tick++) {
            free_slots = 1;
            for (int i = 0; i < 3; i++) {
                const coop_slot_class_t c = orders[o][i];
                const bool went = c == COOP_SLOT_STATE ? state_call() : reliable_call(c);
                since[c] = went ? 0 : since[c] + 1;
                TEST_ASSERT_TRUE_MESSAGE(since[c] <= 2, "a class was passed over twice in a row");
            }
            tick_over(1.0 / 60.0);
        }
    }
}

/* A state packet is a heartbeat: the state answers a due one. */
static void test_the_state_answers_a_due_heartbeat(void) {
    fresh();
    coop_slots_due(&slots, COOP_SLOT_STATE, true);
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(slots.beat_due);
}

/* The game stops retrying: the state waits while the claim may still be retried, then goes;
   given up by time at short frames, not after two of them. */
static void test_a_claim_not_retried_is_given_up_in_time(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    double held_s = 0.0;
    bool went = false;
    for (int frame = 0; frame < 100 && !went; frame++) {
        tick_over(0.5); /* the session ends claims before the tick's own sends */
        free_slots = 1;
        went = state_call();
        held_s += went ? 0.0 : 0.5;
    }
    TEST_ASSERT_TRUE_MESSAGE(went, "a claim nobody retries held the state back for good");
    TEST_ASSERT_TRUE_MESSAGE(held_s >= GIVE_UP_S - 0.5, "given up before its time");
    TEST_ASSERT_TRUE_MESSAGE(held_s <= GIVE_UP_S + 0.5, "a claim left behind held the state back");
}

/* A claim retried every frame is kept at long frames, however long, and one retried every second
   tick keeps its claim and gets its turn. */
static void test_a_claim_retried_is_kept(void) {
    fresh();
    free_slots = 1;
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    tick_over(10.0);
    free_slots = 0;
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    tick_over(10.0);
    free_slots = 1;
    TEST_ASSERT_FALSE_MESSAGE(state_call(), "a claim retried every long frame was given up");
    TEST_ASSERT_TRUE(reliable_call(COOP_SLOT_RECORD));
    fresh();
    bool went = false;
    for (uint32_t tick = 0; tick < 20 && !went; tick++) {
        tick_over(1.0 / 60.0);
        free_slots = 1;
        (void)state_call();
        if (tick % 2U == 1U) {
            went = reliable_call(COOP_SLOT_RECORD);
        }
    }
    TEST_ASSERT_TRUE(went);
}

/* A claim refused on two turns given to it in a row is backpressure: it holds back no one, until
   it loses a slot to another class again. */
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
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_STATE));
        TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* no one took a slot meanwhile */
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
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_PIECE));
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t draw(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}

/* One slot a frame, a record and a piece every frame and no game state. A heartbeat is due on
   every frame (frames a second or more apart) or on some of them (shorter frames); nothing here
   reads the frame's length, so all three keep their turns whatever the spacing. */
static void test_heartbeats_and_reliable_work_rotate_whatever_the_frame_spacing(void) {
    for (int run = 0; run < 1000; run++) {
        fresh();
        const uint32_t due_one_in = 1U + draw() % 4U;
        uint32_t record_missed = 0, piece_missed = 0, beat_missed = 0;
        for (int frame = 0; frame < 200; frame++) {
            tick_over(1.0);
            free_slots = 1;
            const bool due = slots.beat_due || draw() % due_one_in == 0U;
            coop_slots_due(&slots, COOP_SLOT_STATE, due);
            const bool recorded = reliable_call(COOP_SLOT_RECORD);
            const bool pieced = reliable_call(COOP_SLOT_PIECE);
            (void)beat();
            record_missed = recorded ? 0 : record_missed + 1;
            piece_missed = pieced ? 0 : piece_missed + 1;
            beat_missed = !due || !slots.beat_due ? 0 : beat_missed + 1;
            TEST_ASSERT_TRUE_MESSAGE(record_missed <= 2 && piece_missed <= 2, "reliable work was passed over twice in a row");
            TEST_ASSERT_TRUE_MESSAGE(beat_missed <= 2, "a due heartbeat was passed over twice in a row");
        }
    }
}

/* Random demands, callers in random order, and turns with no slot at all: a class that keeps
   asking, the state included, sees at most two turns in a row go to others. A turn nobody takes,
   held for a claim its class left behind, passes no one over; how long that lasts is bounded by
   the give-up. */
static void test_no_class_starves(void) {
    uint32_t worst = 0;
    for (int run = 0; run < 1000; run++) {
        fresh();
        bool wants[COOP_SLOT_CLASSES] = {false};
        uint32_t waited[COOP_SLOT_CLASSES] = {0};
        for (int t = 0; t < 60; t++) {
            tick_over(0.25);
            for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
                wants[c] = wants[c] || draw() % 3U == 0U;
            }
            const bool beat_due = slots.beat_due || draw() % 8U == 0U;
            coop_slots_due(&slots, COOP_SLOT_STATE, beat_due);
            free_slots = draw() % 4U == 0U ? 0U : 1U;
            coop_slot_class_t order[] = {COOP_SLOT_STATE, COOP_SLOT_RECORD, COOP_SLOT_PIECE};
            for (int i = 2; i > 0; i--) {
                const uint32_t j = draw() % (uint32_t)(i + 1);
                const coop_slot_class_t swap = order[i];
                order[i] = order[j];
                order[j] = swap;
            }
            uint32_t served[COOP_SLOT_CLASSES];
            memcpy(served, slots.served, sizeof(served));
            for (int i = 0; i < 3; i++) {
                const coop_slot_class_t c = order[i];
                if (wants[c]) {
                    (void)(c == COOP_SLOT_STATE ? state_call() : reliable_call(c));
                }
            }
            (void)beat(); /* the session's own heartbeat point */
            bool went[COOP_SLOT_CLASSES] = {false};
            bool any_went = false;
            for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
                went[c] = slots.served[c] != served[c]; /* had its turn: a slot, or spent on it */
                any_went = any_went || went[c];
            }
            for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
                if (went[c]) {
                    wants[c] = false;
                    waited[c] = 0;
                } else if (wants[c] && any_went) {
                    waited[c]++;
                    worst = waited[c] > worst ? waited[c] : worst;
                }
            }
        }
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(2, worst, "a waiting class was passed over too often");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_session_goes_first_and_holds_the_rest);
    RUN_TEST(test_records_and_pieces_take_turns);
    RUN_TEST(test_state_records_and_pieces_rotate_whatever_the_call_order);
    RUN_TEST(test_the_state_answers_a_due_heartbeat);
    RUN_TEST(test_a_claim_not_retried_is_given_up_in_time);
    RUN_TEST(test_a_claim_retried_is_kept);
    RUN_TEST(test_a_claim_refused_on_its_own_turn_is_spent);
    RUN_TEST(test_a_refusal_for_bytes_claims_nothing);
    RUN_TEST(test_heartbeats_and_reliable_work_rotate_whatever_the_frame_spacing);
    RUN_TEST(test_no_class_starves);
    return UNITY_END();
}
