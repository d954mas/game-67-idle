#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sync_authority.h"
#include "sync_policy.h"
#include "unity.h"

/* The authority policy alone (sync_policy.h) and what it drives through sync_authority: when a
   flight goes back to the host, the claim on the wire, the owned count, and the contact evidence's
   order. No Box3D. */

void setUp(void) {}
void tearDown(void) {}

/* A flight goes back to the host once it sleeps, touches a moving body, or reaches the age bound;
   until then it stays its thrower's. */
static void test_a_flight_returns_asleep_touched_or_aged(void) {
    sync_policy_flight_in_t in = {.age = SYNC_POLICY_AGE_TICKS - 1u};
    TEST_ASSERT_FALSE(sync_policy_flight_returns(&in));
    in.age = SYNC_POLICY_AGE_TICKS;
    TEST_ASSERT_TRUE(sync_policy_flight_returns(&in));
    in = (sync_policy_flight_in_t){.asleep = true};
    TEST_ASSERT_TRUE(sync_policy_flight_returns(&in));
    in = (sync_policy_flight_in_t){.touched_body = true};
    TEST_ASSERT_TRUE(sync_policy_flight_returns(&in));
}

/* ---- the claim on the wire ---- */

enum { GUEST = 1, OTHER = 2, SEATS = 3 };
static sync_authority_t host, guest, other;
static char errors[3][128];
static const body_sync_id_t BOX = 0x00010005u, HEAVY = 0x00010006u;

static void setup_three(void) {
    sync_authority_init(&host, BODY_SYNC_SEAT_HOST, SEATS, errors[0], sizeof(errors[0]));
    sync_authority_init(&guest, GUEST, SEATS, errors[1], sizeof(errors[1]));
    sync_authority_init(&other, OTHER, SEATS, errors[2], sizeof(errors[2]));
    sync_authority_t *all[3] = {&host, &guest, &other};
    for (int i = 0; i < 3; i++) {
        for (uint8_t seat = 0; seat < SEATS; seat++) {
            sync_authority_seat_joined(all[i], seat);
        }
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_bind(all[i], BOX, BODY_SYNC_SEAT_HOST, 0));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_bind(all[i], HEAVY, BODY_SYNC_SEAT_HOST, 0));
    }
}

static void test_a_claim_with_an_unknown_hold_is_refused_as_format(void) {
    setup_three();
    stub_record_t r = {.type = STUB_REC_CLAIM, .id = BOX, .hold = STUB_HOLD_MAX + 1, .sequence = 1};
    uint8_t buffer[SYNC_AUTHORITY_RECORD_BYTES];
    uint32_t size = stub_wire_put_record(&r, buffer, sizeof(buffer)), stale = 0;
    char why[96];
    TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, sync_authority_receive(&host, GUEST, 1, buffer, size, &stale, why, sizeof(why)));
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, sync_authority_body(&host, BOX)->seat);
    /* And a caller cannot claim with a hold past the claimable ones. */
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, sync_authority_claim(&guest, BOX, (body_sync_hold_t)(BODY_SYNC_HOLD_UNTIL_SETTLED + 1)));
}



int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_flight_returns_asleep_touched_or_aged);
    RUN_TEST(test_a_claim_with_an_unknown_hold_is_refused_as_format);
    return UNITY_END();
}
