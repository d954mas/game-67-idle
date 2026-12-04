#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sync_authority.h"
#include "sync_policy.h"
#include "unity.h"

/* The authority policy alone (sync_policy.h): when a flight goes back to the host and how long a
   contact report outlives its ownership. No Box3D. */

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

/* A late rebind waits out the grace and the longest playback delay. */
static void test_a_rebind_outlasts_the_grace(void) {
    TEST_ASSERT_TRUE((float)sync_policy_rebind_ticks(60) > SYNC_POLICY_GRACE_S * 60.0f);
}

/* A caller cannot claim with a hold past the claimable ones. */
static void test_a_claim_with_an_unknown_hold_is_invalid(void) {
    sync_authority_t *guest = calloc(1, sizeof(*guest));
    char why[128];
    sync_authority_init(guest, 1, 3, why, sizeof(why));
    for (uint8_t seat = 0; seat < 3; seat++) {
        sync_authority_seat_joined(guest, seat);
    }
    const body_sync_id_t box = 0x00010005u;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_bind(guest, box, BODY_SYNC_SEAT_HOST, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, sync_authority_claim(guest, box, (body_sync_hold_t)(BODY_SYNC_HOLD_UNTIL_SETTLED + 1)));
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, sync_authority_body(guest, box)->seat);
    free(guest);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_flight_returns_asleep_touched_or_aged);
    RUN_TEST(test_a_rebind_outlasts_the_grace);
    RUN_TEST(test_a_claim_with_an_unknown_hold_is_invalid);
    return UNITY_END();
}
