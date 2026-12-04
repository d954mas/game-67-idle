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

/* A contact report's grace after its ownership ended grows with the round trip and the playback
   delay, never below a tick, and stops at the cap. */
static void test_the_contact_grace_grows_and_is_capped(void) {
    const uint32_t hz = 60;
    const float cap = SYNC_POLICY_GRACE_MAX_S * (float)hz;
    float prior = 0.0f;
    for (float rtt = 0.0f; rtt <= 200.0f; rtt += 10.0f) {
        float g = sync_policy_grace_ticks(rtt, 6.0f, hz);
        TEST_ASSERT_TRUE(g >= 1.0f && g <= cap && g >= prior);
        prior = g;
    }
    TEST_ASSERT_TRUE(sync_policy_grace_ticks(1000.0f, 6.0f, hz) <= cap);
    TEST_ASSERT_TRUE(sync_policy_grace_ticks(6.0f, 12.0f, hz) > sync_policy_grace_ticks(6.0f, 6.0f, hz));
}

/* A late rebind waits out the grace and the longest playback delay. */
static void test_a_rebind_outlasts_the_grace(void) {
    TEST_ASSERT_TRUE((float)sync_policy_rebind_ticks(60) > SYNC_POLICY_GRACE_MAX_S * 60.0f);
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
    RUN_TEST(test_the_contact_grace_grows_and_is_capped);
    RUN_TEST(test_a_rebind_outlasts_the_grace);
    RUN_TEST(test_a_claim_with_an_unknown_hold_is_invalid);
    return UNITY_END();
}
