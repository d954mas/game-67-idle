#include "coop_slots.h"
#include "unity.h"

#include <stdint.h>

void setUp(void) {}
void tearDown(void) {}

#define WAIT_S 2.0

static coop_slots_t slots;

static void fresh(void) { coop_slots_reset(&slots, WAIT_S); }

static void test_the_session_goes_first_and_holds_the_rest(void) {
    fresh();
    coop_slots_due(&slots, COOP_SLOT_SESSION, true);
    TEST_ASSERT_TRUE(coop_slots_may(&slots, COOP_SLOT_SESSION, 0.0));
    for (int c = COOP_SLOT_HEARTBEAT; c < COOP_SLOT_CLASSES; c++) {
        TEST_ASSERT_FALSE(coop_slots_may(&slots, (coop_slot_class_t)c, 0.0));
    }
    coop_slots_due(&slots, COOP_SLOT_SESSION, false);
    for (int c = 0; c < COOP_SLOT_CLASSES; c++) {
        TEST_ASSERT_TRUE(coop_slots_may(&slots, (coop_slot_class_t)c, 0.0));
    }
}

static void test_records_and_pieces_take_turns(void) {
    fresh();
    coop_slots_refused(&slots, COOP_SLOT_RECORD, 0.0);
    coop_slots_refused(&slots, COOP_SLOT_PIECE, 0.0);
    coop_slots_took(&slots, COOP_SLOT_RECORD);
    coop_slots_refused(&slots, COOP_SLOT_RECORD, 0.1);
    TEST_ASSERT_FALSE(coop_slots_may(&slots, COOP_SLOT_RECORD, 0.1));
    TEST_ASSERT_TRUE(coop_slots_may(&slots, COOP_SLOT_PIECE, 0.1));
    coop_slots_took(&slots, COOP_SLOT_PIECE);
    coop_slots_refused(&slots, COOP_SLOT_PIECE, 0.2);
    TEST_ASSERT_TRUE(coop_slots_may(&slots, COOP_SLOT_RECORD, 0.2));
    TEST_ASSERT_FALSE(coop_slots_may(&slots, COOP_SLOT_PIECE, 0.2));
}

static void test_state_gives_way_to_waiting_work(void) {
    fresh();
    TEST_ASSERT_TRUE(coop_slots_may(&slots, COOP_SLOT_STATE, 0.0));
    coop_slots_refused(&slots, COOP_SLOT_RECORD, 0.0);
    TEST_ASSERT_FALSE(coop_slots_may(&slots, COOP_SLOT_STATE, 0.5));
    coop_slots_took(&slots, COOP_SLOT_RECORD);
    TEST_ASSERT_TRUE(coop_slots_may(&slots, COOP_SLOT_STATE, 0.5));
    coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, true);
    TEST_ASSERT_FALSE(coop_slots_may(&slots, COOP_SLOT_STATE, 0.5));
}

static void test_a_refusal_not_retried_is_given_up(void) {
    fresh();
    coop_slots_refused(&slots, COOP_SLOT_PIECE, 10.0);
    TEST_ASSERT_TRUE(coop_slots_waiting(&slots, COOP_SLOT_PIECE, 10.0 + WAIT_S * 0.9));
    TEST_ASSERT_FALSE(coop_slots_may(&slots, COOP_SLOT_STATE, 10.0 + WAIT_S * 0.9));
    TEST_ASSERT_FALSE(coop_slots_waiting(&slots, COOP_SLOT_PIECE, 10.0 + WAIT_S));
    TEST_ASSERT_TRUE(coop_slots_may(&slots, COOP_SLOT_STATE, 10.0 + WAIT_S));
}

/* One slot a turn; in each turn the classes ask in the session's order (a due heartbeat, the
   game's record, a baseline piece, the game's state) and the first one allowed takes it. */
static coop_slot_class_t turn(const bool wants[COOP_SLOT_CLASSES], double now_s) {
    static const coop_slot_class_t order[] = {COOP_SLOT_HEARTBEAT, COOP_SLOT_RECORD, COOP_SLOT_PIECE, COOP_SLOT_STATE};
    coop_slot_class_t taken = COOP_SLOT_CLASSES;
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        coop_slot_class_t c = order[i];
        if (!wants[c]) {
            continue;
        }
        if (taken == COOP_SLOT_CLASSES && coop_slots_may(&slots, c, now_s)) {
            coop_slots_took(&slots, c);
            taken = c;
        } else {
            coop_slots_refused(&slots, c, now_s);
        }
    }
    return taken;
}

static void test_a_due_heartbeat_goes_at_least_every_second_turn(void) {
    fresh();
    bool wants[COOP_SLOT_CLASSES] = {false};
    wants[COOP_SLOT_RECORD] = wants[COOP_SLOT_PIECE] = wants[COOP_SLOT_STATE] = true;
    uint32_t since_beat = 0, since_record = 0, since_piece = 0;
    for (int t = 0; t < 100; t++) {
        wants[COOP_SLOT_HEARTBEAT] = true;
        coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, true);
        coop_slot_class_t taken = turn(wants, 0.1 * t);
        since_beat = taken == COOP_SLOT_HEARTBEAT ? 0 : since_beat + 1;
        since_record = taken == COOP_SLOT_RECORD ? 0 : since_record + 1;
        since_piece = taken == COOP_SLOT_PIECE ? 0 : since_piece + 1;
        TEST_ASSERT_TRUE(since_beat < 2);
        TEST_ASSERT_TRUE(since_record < 4 && since_piece < 4);
    }
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t draw(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}

/* Random wants and outcomes: a class that keeps asking goes within a few turns, whatever else
   asks, and the state goes whenever nothing else waits. */
static void test_no_class_starves(void) {
    for (int run = 0; run < 1000; run++) {
        fresh();
        bool wants[COOP_SLOT_CLASSES] = {false};
        uint32_t waited[COOP_SLOT_CLASSES] = {0};
        for (int t = 0; t < 60; t++) {
            const double now = 0.05 * t;
            for (int c = COOP_SLOT_HEARTBEAT; c <= COOP_SLOT_PIECE; c++) {
                if (!wants[c] && draw() % 3U == 0U) {
                    wants[c] = true;
                }
            }
            wants[COOP_SLOT_STATE] = draw() % 2U == 0U;
            coop_slots_due(&slots, COOP_SLOT_HEARTBEAT, wants[COOP_SLOT_HEARTBEAT]);
            const bool link_full = draw() % 4U == 0U;
            coop_slot_class_t taken = COOP_SLOT_CLASSES;
            if (!link_full) {
                taken = turn(wants, now);
            } else {
                for (int c = COOP_SLOT_HEARTBEAT; c <= COOP_SLOT_PIECE; c++) {
                    if (wants[c]) {
                        coop_slots_refused(&slots, (coop_slot_class_t)c, now);
                    }
                }
            }
            for (int c = COOP_SLOT_HEARTBEAT; c <= COOP_SLOT_PIECE; c++) {
                if (taken == (coop_slot_class_t)c) {
                    wants[c] = false;
                    waited[c] = 0;
                } else if (wants[c] && !link_full) {
                    waited[c]++;
                    TEST_ASSERT_TRUE_MESSAGE(waited[c] <= 3, "a waiting class was passed over too often");
                }
            }
        }
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_session_goes_first_and_holds_the_rest);
    RUN_TEST(test_records_and_pieces_take_turns);
    RUN_TEST(test_state_gives_way_to_waiting_work);
    RUN_TEST(test_a_refusal_not_retried_is_given_up);
    RUN_TEST(test_a_due_heartbeat_goes_at_least_every_second_turn);
    RUN_TEST(test_no_class_starves);
    return UNITY_END();
}
