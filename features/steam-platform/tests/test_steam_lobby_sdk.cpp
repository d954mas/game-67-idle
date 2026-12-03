/* The lobby's pure-C rules against the SDK's own definitions. Needs the SDK's headers, not a
   Steam client. */

#include "features/steam_platform/steam_lobby.h"
#include "unity.h"

#include <steam/isteamfriends.h>
#include <steam/isteammatchmaking.h>
#include <steam/steamclientpublic.h>

void setUp(void) {}
void tearDown(void) {}

static_assert(STEAM_LOBBY_KEY_MAX == k_nMaxLobbyKeyLength, "lobby key length");
static_assert(STEAM_LOBBY_CONNECT_MAX == k_cchMaxRichPresenceValueLength, "join string length");

namespace {

/* Each field at and around every edge CSteamID::IsValid and IsLobby check; account 0 is
   refused on top of what the SDK checks. */
void test_a_lobby_id_is_what_csteamid_calls_a_valid_lobby(void) {
    const uint64_t universes[] = {0, 1, 2, 3, 4, 5, 255};
    const uint64_t types[] = {0, 1, 7, 8, 9, 10, 11, 15};
    const uint64_t instances[] = {0, 1, k_EChatInstanceFlagMMSLobby, k_EChatInstanceFlagLobby, k_EChatInstanceFlagClan, k_EChatInstanceFlagLobby | 1, k_unSteamAccountInstanceMask};
    const uint64_t accounts[] = {0, 1, 0xFFFFFFFF};
    int valid = 0;
    for (uint64_t universe : universes) {
        for (uint64_t type : types) {
            for (uint64_t instance : instances) {
                for (uint64_t account : accounts) {
                    const uint64_t id = (universe << 56) | (type << 52) | (instance << 32) | account;
                    const CSteamID sdk(static_cast<uint64>(id));
                    const bool expected = sdk.IsValid() && sdk.IsLobby() && account != 0;
                    valid += expected ? 1 : 0;
                    TEST_ASSERT_EQUAL_MESSAGE(expected, steam_lobby_id_valid(id), "disagrees with CSteamID::IsLobby");
                }
            }
        }
    }
    TEST_ASSERT_EQUAL_INT(4 * 3 * 2, valid);
}

void test_a_member_is_what_csteamid_calls_a_valid_individual(void) {
    const uint64_t universes[] = {0, 1, 4, 5};
    const uint64_t types[] = {0, 1, 2, 8};
    const uint64_t instances[] = {0, 1, 2, k_EChatInstanceFlagLobby | 1};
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
                    TEST_ASSERT_EQUAL_MESSAGE(expected, steam_lobby_member_valid(id), "disagrees with CSteamID::IsValid");
                }
            }
        }
    }
    TEST_ASSERT_EQUAL_INT(2 * 1 * 1 * 2, valid);
}

void test_enter_responses_and_member_changes_are_the_sdks(void) {
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_OK, steam_lobby_enter_outcome(k_EChatRoomEnterResponseSuccess, false));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_GONE, steam_lobby_enter_outcome(k_EChatRoomEnterResponseDoesntExist, false));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_FULL, steam_lobby_enter_outcome(k_EChatRoomEnterResponseFull, false));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_ERROR, steam_lobby_enter_outcome(k_EChatRoomEnterResponseError, false));
    const EChatRoomEnterResponse denied[] = {k_EChatRoomEnterResponseNotAllowed,  k_EChatRoomEnterResponseBanned,           k_EChatRoomEnterResponseLimited,
                                             k_EChatRoomEnterResponseClanDisabled, k_EChatRoomEnterResponseCommunityBan,    k_EChatRoomEnterResponseMemberBlockedYou,
                                             k_EChatRoomEnterResponseYouBlockedMember};
    for (EChatRoomEnterResponse response : denied) {
        TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_DENIED, steam_lobby_enter_outcome(static_cast<uint32_t>(response), false));
    }
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_JOINED, steam_lobby_member_change(k_EChatMemberStateChangeEntered));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_LEFT, steam_lobby_member_change(k_EChatMemberStateChangeLeft));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_DROPPED, steam_lobby_member_change(k_EChatMemberStateChangeDisconnected));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_KICKED, steam_lobby_member_change(k_EChatMemberStateChangeKicked));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_KICKED, steam_lobby_member_change(k_EChatMemberStateChangeBanned));
    /* Every flag the SDK counts as removed reads as removed. */
    for (uint32_t flags = 0; flags < 0x20; flags++) {
        const steam_lobby_change_t change = steam_lobby_member_change(flags);
        const bool removed = BChatMemberStateChangeRemoved(flags) != 0;
        TEST_ASSERT_EQUAL(removed, change == STEAM_LOBBY_CHANGE_LEFT || change == STEAM_LOBBY_CHANGE_DROPPED || change == STEAM_LOBBY_CHANGE_KICKED);
    }
}

} // namespace

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_a_lobby_id_is_what_csteamid_calls_a_valid_lobby);
    RUN_TEST(test_a_member_is_what_csteamid_calls_a_valid_individual);
    RUN_TEST(test_enter_responses_and_member_changes_are_the_sdks);
    return UNITY_END();
}
