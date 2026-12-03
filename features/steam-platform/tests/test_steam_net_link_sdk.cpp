/* The Steam link's pure-C rules against the SDK's own definitions, where the SDK has one in a
   header. Needs the SDK's headers, not a Steam client. */

#include "steam_net_link_common.h"
#include "unity.h"

#include <steam/steamclientpublic.h>

void setUp(void) {}
void tearDown(void) {}

namespace {

/* Each SteamID field at and around every edge CSteamID::IsValid checks, in every combination. */
void test_a_p2p_target_is_what_csteamid_calls_a_valid_individual(void) {
    const uint64_t universes[] = {0, 1, 2, 3, 4, 5, 255};
    const uint64_t types[] = {0, 1, 2, 3, 7, 10, 11, 15};
    const uint64_t instances[] = {0, 1, 2, 4, 0xFFFFF};
    const uint64_t accounts[] = {0, 1, 0xFFFFFFFF};
    int valid = 0;
    for (uint64_t universe : universes) {
        for (uint64_t type : types) {
            for (uint64_t instance : instances) {
                for (uint64_t account : accounts) {
                    const uint64_t id = (universe << 56) | (type << 52) | (instance << 32) | account;
                    const CSteamID sdk(static_cast<uint64>(id));
                    const bool expected = sdk.IsValid() && sdk.BIndividualAccount();
                    valid += expected ? 1 : 0;
                    TEST_ASSERT_EQUAL_MESSAGE(expected, steam_net_link_steam_id_valid(id), "disagrees with CSteamID::IsValid");
                }
            }
        }
    }
    /* Four universes, the default instance, two account numbers. */
    TEST_ASSERT_EQUAL_INT(4 * 2, valid);
}

} // namespace

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_p2p_target_is_what_csteamid_calls_a_valid_individual);
    return UNITY_END();
}
