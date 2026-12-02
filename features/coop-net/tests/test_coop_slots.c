#include "coop_slots.h"
#include "unity.h"

#include <stdint.h>

void setUp(void) {}
void tearDown(void) {}

#define HEARTBEAT_S 1.0
#define GIVE_UP_S (2.0 * HEARTBEAT_S)

static coop_slots_t slots;

/* A fake path: one message slot, freed `drain` ticks after a transmission (the peer reads it a
   tick or more later); RECORD may be refused always, as by a link short of room. */
static struct {
    double clock_s;
    uint32_t tick;
    uint32_t drain;
    uint32_t free_at;
    bool refuse_records;
    double state_sent_s;
    uint32_t sent[COOP_SLOT_CLASSES];
} link;

static void fresh(uint32_t drain) {
    coop_slots_reset(&slots, GIVE_UP_S, HEARTBEAT_S);
    link.clock_s = 0.0;
    link.tick = 0;
    link.drain = drain;
    link.free_at = 0;
    link.refuse_records = false;
    link.state_sent_s = 0.0;
    for (int c = 0; c < COOP_SLOT_CLASSES; c++) {
        link.sent[c] = 0;
    }
}

/* The start of a tick of `frame_s` seconds, as the session runs it: claims and turns first, then
   the heartbeat restated. */
static void next_tick(double frame_s) {
    link.clock_s += frame_s;
    link.tick++;
    coop_slots_end_tick(&slots, link.clock_s);
    coop_slots_due(&slots, COOP_SLOT_STATE, link.clock_s - link.state_sent_s >= HEARTBEAT_S);
}

static bool try_link(coop_slot_class_t which) {
    if (link.tick < link.free_at || (which == COOP_SLOT_RECORD && link.refuse_records)) {
        coop_slots_full(&slots, which);
        return false;
    }
    link.free_at = link.tick + link.drain;
    link.sent[which]++;
    if (which == COOP_SLOT_STATE) {
        link.state_sent_s = link.clock_s;
    }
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

static bool call(coop_slot_class_t which) { return which == COOP_SLOT_STATE ? state_call() : reliable_call(which); }

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t draw(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32);
}

static void shuffle(coop_slot_class_t order[3]) {
    for (int i = 2; i > 0; i--) {
        const uint32_t j = draw() % (uint32_t)(i + 1);
        const coop_slot_class_t swap = order[i];
        order[i] = order[j];
        order[j] = swap;
    }
}

static void test_the_session_goes_first_and_holds_the_rest(void) {
    fresh(1);
    coop_slots_due(&slots, COOP_SLOT_SESSION, true);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_SESSION));
    for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
        TEST_ASSERT_FALSE(coop_slots_ask(&slots, (coop_slot_class_t)c));
    }
}

/* The first class in the order that waits holds the turn; a transmission sends it to the back; a
   refusal changes nothing. */
static void test_the_turn_follows_the_order_of_transmissions(void) {
    fresh(1);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_PIECE)); /* nothing waits ahead of it */
    coop_slots_took(&slots, COOP_SLOT_STATE);                  /* order: record, piece, state */
    coop_slots_full(&slots, COOP_SLOT_PIECE);                  /* a refusal: a claim, same place */
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_RECORD)); /* ahead of the piece */
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_STATE)); /* behind the waiting piece */
    coop_slots_took(&slots, COOP_SLOT_RECORD);                  /* order: piece, state, record */
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_STATE));
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_PIECE));
    coop_slots_took(&slots, COOP_SLOT_PIECE);                   /* order: state, record, piece */
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_STATE));  /* its claim, and first */
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_RECORD));
}

/* A state packet is a heartbeat: the state answers a due one. */
static void test_the_state_answers_a_due_heartbeat(void) {
    fresh(1);
    next_tick(HEARTBEAT_S);
    TEST_ASSERT_TRUE(slots.beat_due);
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(slots.beat_due);
}

/* The game stops retrying at frames half a second apart: the record passes its turn at the hold
   limit, so the state goes, and its claim is given up after two heartbeats, not after two frames.
   A claim retried every long frame is kept. */
static void test_a_claim_is_given_up_in_time_and_kept_by_retries(void) {
    fresh(1);
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD)); /* the slot is busy: a claim */
    double held_s = 0.0, claimed_s = 0.0;
    bool went = false;
    for (int frame = 0; frame < 100 && slots.claim[COOP_SLOT_RECORD]; frame++) {
        next_tick(0.5);
        if (!went) {
            went = state_call();
            held_s += went ? 0.0 : 0.5;
        }
        claimed_s += slots.claim[COOP_SLOT_RECORD] ? 0.5 : 0.0;
    }
    TEST_ASSERT_TRUE_MESSAGE(went, "a claim nobody retries held the state back for good");
    TEST_ASSERT_TRUE_MESSAGE(held_s <= HEARTBEAT_S + 0.5, "a claim left behind held the state past the hold limit");
    TEST_ASSERT_TRUE_MESSAGE(claimed_s >= GIVE_UP_S - 0.5, "given up before its time");
    TEST_ASSERT_TRUE_MESSAGE(claimed_s <= GIVE_UP_S + 0.5, "a claim left behind was never given up");
    fresh(1);
    TEST_ASSERT_TRUE(state_call());
    TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    for (int frame = 0; frame < 3; frame++) {
        next_tick(10.0);
        link.free_at = UINT32_MAX;
        TEST_ASSERT_FALSE(reliable_call(COOP_SLOT_RECORD));
    }
    TEST_ASSERT_TRUE_MESSAGE(slots.claim[COOP_SLOT_RECORD], "a claim retried every long frame was given up");
}

static void test_a_refusal_for_bytes_claims_nothing(void) {
    fresh(1);
    coop_slots_took(&slots, COOP_SLOT_STATE);
    coop_slots_want(&slots, COOP_SLOT_RECORD);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_RECORD));
    coop_slots_drop(&slots, COOP_SLOT_RECORD);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_PIECE));
}

/* Many transmissions of two classes and none of the third: the third, transmitted longest ago,
   still holds the turn when all three wait. No counter to wrap. */
static void test_the_order_survives_any_number_of_transmissions(void) {
    fresh(1);
    for (uint32_t i = 0; i < 300000U; i++) {
        coop_slots_took(&slots, i % 2U == 0U ? COOP_SLOT_STATE : COOP_SLOT_RECORD);
    }
    coop_slots_full(&slots, COOP_SLOT_STATE);
    coop_slots_full(&slots, COOP_SLOT_RECORD);
    coop_slots_full(&slots, COOP_SLOT_PIECE);
    TEST_ASSERT_TRUE(coop_slots_ask(&slots, COOP_SLOT_PIECE));
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_STATE));
    TEST_ASSERT_FALSE(coop_slots_ask(&slots, COOP_SLOT_RECORD));
}

/* Counted in actual transmissions: one slot freed every `drain` ticks, classes asking every tick
   in a random order, a heartbeat point at the end of each tick, frames from 1/60 s to 2 s. While
   the slot frees within a holder's turn (three ticks, or the hold limit), a class that keeps
   asking transmits within three slots, the two others' and its own, and the state at least every
   two heartbeats. A slower link, under a message a heartbeat, cannot carry the heartbeat itself. */
static void test_every_class_that_keeps_asking_transmits_whatever_the_drain(void) {
    uint32_t worst_slots = 0;
    for (int run = 0; run < 1000; run++) {
        static const double frames_s[] = {1.0 / 60.0, 1.0 / 30.0, 1.0, 2.0};
        const uint32_t drain = 1U + draw() % 4U;
        const double frame_s = frames_s[draw() % 4U];
        fresh(drain);
        bool asks[COOP_SLOT_CLASSES] = {false};
        for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
            asks[c] = draw() % 4U != 0U;
        }
        uint32_t since_tick[COOP_SLOT_CLASSES] = {0};
        double state_since_s = 0.0;
        for (int t = 0; t < 400; t++) {
            next_tick(frame_s);
            coop_slot_class_t order[3] = {COOP_SLOT_STATE, COOP_SLOT_RECORD, COOP_SLOT_PIECE};
            shuffle(order);
            uint32_t before[COOP_SLOT_CLASSES];
            for (int c = 0; c < COOP_SLOT_CLASSES; c++) {
                before[c] = link.sent[c];
            }
            for (int i = 0; i < 3; i++) {
                if (asks[order[i]]) {
                    (void)call(order[i]);
                }
            }
            (void)beat();
            const bool drains_in_turn = link.drain <= 3U || (double)link.drain * frame_s <= HEARTBEAT_S;
            for (int c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
                since_tick[c] = link.sent[c] != before[c] ? 0 : since_tick[c] + 1;
                if (asks[c] && drains_in_turn) {
                    const uint32_t slots_waited = (since_tick[c] + link.drain - 1U) / link.drain;
                    worst_slots = slots_waited > worst_slots ? slots_waited : worst_slots;
                }
            }
            state_since_s = link.sent[COOP_SLOT_STATE] != before[COOP_SLOT_STATE] ? 0.0 : state_since_s + frame_s;
            if ((double)link.drain * frame_s <= HEARTBEAT_S) {
                TEST_ASSERT_TRUE_MESSAGE(state_since_s <= 2.0 * HEARTBEAT_S + frame_s, "the state went quiet for more than two heartbeats");
            }
        }
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(3, worst_slots, "a class that keeps asking waited more than three slots");
}

/* The link refuses every record, as when short of room: the record holds the turn no longer than
   the hold limit, and the state and the pieces keep transmitting. */
static void test_a_class_the_link_keeps_refusing_holds_back_no_one_for_long(void) {
    for (int run = 0; run < 1000; run++) {
        const uint32_t drain = 1U + draw() % 4U;
        fresh(drain);
        link.refuse_records = true;
        const bool game_state = draw() % 2U == 0U;
        double state_since_s = 0.0;
        uint32_t pieces_before = 0, piece_since = 0;
        for (int t = 0; t < 600; t++) {
            next_tick(1.0 / 60.0);
            const uint32_t states = link.sent[COOP_SLOT_STATE];
            pieces_before = link.sent[COOP_SLOT_PIECE];
            coop_slot_class_t order[3] = {COOP_SLOT_STATE, COOP_SLOT_RECORD, COOP_SLOT_PIECE};
            shuffle(order);
            for (int i = 0; i < 3; i++) {
                if (order[i] != COOP_SLOT_STATE || game_state) {
                    (void)call(order[i]);
                }
            }
            (void)beat();
            state_since_s = link.sent[COOP_SLOT_STATE] != states ? 0.0 : state_since_s + 1.0 / 60.0;
            piece_since = link.sent[COOP_SLOT_PIECE] != pieces_before ? 0 : piece_since + 1;
            TEST_ASSERT_TRUE_MESSAGE(state_since_s <= 2.0 * HEARTBEAT_S, "a refused record held the state back");
            TEST_ASSERT_TRUE_MESSAGE(piece_since <= (uint32_t)(2.0 * HEARTBEAT_S * 60.0), "a refused record held the pieces back");
        }
        TEST_ASSERT_EQUAL_UINT32(0, link.sent[COOP_SLOT_RECORD]);
    }
}

/* An outbox that never empties, a slot freed every tick: past the handshake the state still goes
   within a heartbeat of being due, ahead of the session's next message, and the session goes on. */
static void test_a_full_outbox_holds_the_heartbeat_back_at_most_a_heartbeat(void) {
    fresh(1);
    const double frame_s = 1.0 / 60.0;
    double last_state_s = 0.0, worst_gap_s = 0.0;
    uint32_t session_sent = 0;
    for (int t = 0; t < 600; t++) {
        next_tick(frame_s);
        coop_slots_due(&slots, COOP_SLOT_SESSION, true);
        coop_slots_overdue(&slots, link.clock_s - link.state_sent_s >= 2.0 * HEARTBEAT_S);
        const uint32_t before = link.sent[COOP_SLOT_SESSION];
        if (coop_slots_ask(&slots, COOP_SLOT_SESSION) && link.tick >= link.free_at) {
            link.free_at = link.tick + link.drain;
            link.sent[COOP_SLOT_SESSION]++;
            coop_slots_took(&slots, COOP_SLOT_SESSION);
        }
        session_sent += link.sent[COOP_SLOT_SESSION] - before;
        if (beat()) {
            const double gap = link.clock_s - last_state_s;
            worst_gap_s = gap > worst_gap_s ? gap : worst_gap_s;
            last_state_s = link.clock_s;
        }
        coop_slots_overdue(&slots, link.clock_s - link.state_sent_s >= 2.0 * HEARTBEAT_S);
    }
    TEST_ASSERT_TRUE_MESSAGE(link.sent[COOP_SLOT_STATE] >= 4, "the state never went past the outbox");
    TEST_ASSERT_TRUE_MESSAGE(worst_gap_s <= 2.0 * HEARTBEAT_S + 2.0 * frame_s, "the outbox held the heartbeat back past a heartbeat");
    TEST_ASSERT_TRUE_MESSAGE(session_sent > 500, "the session stopped behind the state");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_session_goes_first_and_holds_the_rest);
    RUN_TEST(test_the_turn_follows_the_order_of_transmissions);
    RUN_TEST(test_the_state_answers_a_due_heartbeat);
    RUN_TEST(test_a_claim_is_given_up_in_time_and_kept_by_retries);
    RUN_TEST(test_a_refusal_for_bytes_claims_nothing);
    RUN_TEST(test_the_order_survives_any_number_of_transmissions);
    RUN_TEST(test_every_class_that_keeps_asking_transmits_whatever_the_drain);
    RUN_TEST(test_a_class_the_link_keeps_refusing_holds_back_no_one_for_long);
    RUN_TEST(test_a_full_outbox_holds_the_heartbeat_back_at_most_a_heartbeat);
    return UNITY_END();
}
