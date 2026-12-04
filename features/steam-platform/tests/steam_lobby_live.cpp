/* Lobbies live on the developer's Steam client as Spacewar (480), on one account, end to end as
   far as one account goes: a friends-only lobby, its data, the owner entering it again, a lobby
   gone once left, a leave while a create is in flight, a full call table, a refused start that
   starts again, and the lobby's callbacks fed raw. coop-net's flow over a real lobby is the
   steam-coop-lobby binding's live run. What needs a second account (an invite accepted, another
   member's join and leave, an owner change) is in the README's list for the two-account run.
   SteamIDs are never printed. */

#include "features/steam_platform/steam_lobby.h"
#include "features/steam_platform/steam_net_link.h"
#include "features/steam_platform/steam_platform.h"
#include "steam_live.hpp"
#include "steam_net_link_harness.hpp"
#include "steam_platform_internal.h"
#include "unity.h"

#include <steam/isteammatchmaking.h>
#include <steam/isteamfriends.h>

#include <cstdio>
#include <cstring>
#include <type_traits>
#include <vector>

void setUp(void) { steam_live::case_began(); }
void tearDown(void) {
    steam_lobby_leave();
    steam_live::pass(0.1);
    steam_live::case_ended(Unity.CurrentTestName);
}

namespace {


constexpr const char *KEY_NAME = "coop";

std::vector<steam_lobby_event_t> s_events;

void pull() {
    steam_lobby_event_t event;
    while (steam_lobby_next_event(&event)) {
        s_events.push_back(event);
    }
}

const steam_lobby_event_t *wait_for(steam_lobby_event_type_t type, double limit_s) {
    s_events.clear();
    const steam_lobby_event_t *found = nullptr;
    steam_live::pass_until(limit_s, [&] {
        pull();
        for (const steam_lobby_event_t &e : s_events) {
            if (e.type == type) {
                found = &e;
                return true;
            }
        }
        return false;
    });
    return found;
}

/* The answer to a create already asked. */
uint64_t create_lobby_answer() {
    const steam_lobby_event_t *created = wait_for(STEAM_LOBBY_EVENT_CREATED, 20.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(created, "no CREATED within 20 s");
    printf("created: ok %d, EResult %d\n", created->ok ? 1 : 0, created->result);
    TEST_ASSERT_TRUE(created->ok);
    TEST_ASSERT_TRUE(steam_lobby_id_valid(created->lobby));
    TEST_ASSERT_TRUE(steam_lobby_current() == created->lobby);
    return created->lobby;
}

uint64_t create_lobby() {
    TEST_ASSERT_TRUE(steam_lobby_create(4));
    return create_lobby_answer();
}

const char *enter_name(steam_lobby_enter_t enter) {
    switch (enter) {
    case STEAM_LOBBY_ENTER_OK: return "OK";
    case STEAM_LOBBY_ENTER_FULL: return "FULL";
    case STEAM_LOBBY_ENTER_GONE: return "GONE";
    case STEAM_LOBBY_ENTER_DENIED: return "DENIED";
    default: return "ERROR";
    }
}

uint64_t self_id() { return steam_platform_user(); }

/* With the listener table full, start is refused and leaves nothing behind (no listener, no
   hook), so it starts once there is room. */
void test_a_refused_start_starts_again_once_there_is_room(void) {
    struct filler {
        static void fn(void *, int, const void *, size_t) {}
    };
    int filled = 0;
    while (filled < STEAM_PLATFORM_INTERNAL_MAX_LISTENERS && steam_platform_internal_listen(990000 + filled, filler::fn, nullptr)) {
        filled++;
    }
    TEST_ASSERT_TRUE(filled > 0);
    TEST_ASSERT_FALSE(steam_lobby_start());
    for (int i = 0; i < filled; i++) {
        steam_platform_internal_unlisten(990000 + i, filler::fn, nullptr);
    }
    TEST_ASSERT_TRUE(steam_lobby_start());
}

void test_a_lobby_is_made_read_entered_by_its_owner_and_gone_once_left(void) {
    TEST_ASSERT_FALSE(steam_lobby_create(0));
    TEST_ASSERT_FALSE(steam_lobby_create(STEAM_LOBBY_MEMBERS_MAX + 1));
    const uint64_t lobby = create_lobby();
    const uint64_t self = self_id();
    TEST_ASSERT_TRUE(steam_lobby_current() == lobby);
    TEST_ASSERT_TRUE(steam_lobby_owner() == self);
    uint64_t members[4] = {};
    TEST_ASSERT_EQUAL_UINT32(1, steam_lobby_members(members, 4));
    TEST_ASSERT_TRUE(members[0] == self);
    TEST_ASSERT_FALSE(steam_lobby_create(4));

    const char *card = "p5.b0123456789abcdef";
    TEST_ASSERT_TRUE(steam_lobby_set_data(KEY_NAME, card));
    char read[STEAM_LOBBY_VALUE_MAX + 1];
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_OK, steam_lobby_data(KEY_NAME, read, sizeof read));
    TEST_ASSERT_EQUAL_STRING(card, read);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_OK, steam_lobby_data("unset", read, sizeof read));
    TEST_ASSERT_EQUAL_STRING("", read);
    char small[4];
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_REFUSED, steam_lobby_data(KEY_NAME, small, sizeof small));
    TEST_ASSERT_EQUAL_STRING("", small);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_NONE, steam_lobby_data("a key", read, sizeof read));
    TEST_ASSERT_FALSE(steam_lobby_set_data("a key", "x"));
    char long_value[STEAM_LOBBY_VALUE_MAX + 2];
    memset(long_value, 'v', sizeof long_value - 1);
    long_value[sizeof long_value - 1] = '\0';
    TEST_ASSERT_FALSE(steam_lobby_set_data("long", long_value));
    /* A value only another client could write: Steam takes it, this side refuses to read it. */
    TEST_ASSERT_TRUE(SteamMatchmaking()->SetLobbyData(CSteamID(static_cast<uint64>(lobby)), "raw", "a\x01z"));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_REFUSED, steam_lobby_data("raw", read, sizeof read));
    const steam_lobby_event_t *data = wait_for(STEAM_LOBBY_EVENT_DATA, 5.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(data, "the owner's own data change was not heard as DATA");
    TEST_ASSERT_TRUE(data->lobby == lobby);

    TEST_ASSERT_TRUE(steam_lobby_set_join_presence(true));
    TEST_ASSERT_TRUE(steam_lobby_invite_dialog());
    TEST_ASSERT_TRUE(steam_lobby_set_join_presence(false));
    char id[32];
    snprintf(id, sizeof id, "%llu", static_cast<unsigned long long>(lobby));
    const char *argv[] = {"game", "+connect_lobby", id};
    TEST_ASSERT_TRUE(steam_lobby_launch_lobby(3, argv) == lobby);

    /* The owner enters its own lobby again, as a guest of one account does: Steam answers it. */
    TEST_ASSERT_TRUE(steam_lobby_join(lobby));
    TEST_ASSERT_FALSE(steam_lobby_join(lobby));
    const steam_lobby_event_t *again = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(again, "no ENTERED within 20 s");
    printf("owner enters its own lobby: Steam answered EChatRoomEnterResponse %d, read %s\n", again->result, enter_name(again->enter));
    TEST_ASSERT_EQUAL_INT(k_EChatRoomEnterResponseSuccess, again->result);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_OK, again->enter);
    TEST_ASSERT_TRUE(again->member == self && again->lobby == lobby);
    TEST_ASSERT_TRUE(steam_lobby_current() == lobby);

    steam_lobby_leave();
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    TEST_ASSERT_EQUAL_UINT32(0, steam_lobby_members(members, 4));
    TEST_ASSERT_TRUE(steam_lobby_owner() == 0);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_NONE, steam_lobby_data(KEY_NAME, read, sizeof read));
    steam_live::pass(1.0);
    TEST_ASSERT_TRUE(steam_lobby_join(lobby));
    const steam_lobby_event_t *gone = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(gone, "no ENTERED within 20 s");
    printf("the left, empty lobby: Steam answered EChatRoomEnterResponse %d, read %s\n", gone->result, enter_name(gone->enter));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_GONE, gone->enter);
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
}

/* A leave abandons a create in flight, and a create asked at once takes it over (Steam refuses a
   second create until it answers the first): one CREATED, with the size asked last. */
void test_a_leave_while_creating_lets_the_next_create_go(void) {
    TEST_ASSERT_TRUE(steam_lobby_create(4));
    TEST_ASSERT_FALSE(steam_lobby_create(4));
    steam_lobby_leave();
    TEST_ASSERT_TRUE(steam_lobby_create(3));
    const uint64_t lobby = create_lobby_answer();
    s_events.clear();
    steam_live::pass_until(3.0, [] {
        pull();
        return false;
    });
    int created = 0;
    for (const steam_lobby_event_t &e : s_events) {
        created += e.type == STEAM_LOBBY_EVENT_CREATED ? 1 : 0;
    }
    TEST_ASSERT_EQUAL_INT(0, created);
    TEST_ASSERT_TRUE(steam_lobby_current() == lobby);
    uint64_t members[4] = {};
    TEST_ASSERT_EQUAL_UINT32(1, steam_lobby_members(members, 4));
    TEST_ASSERT_EQUAL_INT(3, SteamMatchmaking()->GetLobbyMemberLimit(CSteamID(static_cast<uint64>(lobby))));
}

/* With no room to hear an answer, nothing is asked of Steam. */
void test_a_full_call_table_asks_steam_nothing(void) {
    struct filler {
        static void fn(void *, int, const void *, size_t, bool) {}
    };
    const uint64_t base = 0x7E57000000000000ull;
    uint32_t filled = 0;
    while (filled < STEAM_PLATFORM_INTERNAL_MAX_CALLS && steam_platform_internal_await_call(base + filled, 1, filler::fn, nullptr)) {
        filled++;
    }
    TEST_ASSERT_EQUAL_UINT32(0, steam_platform_internal_call_room());
    TEST_ASSERT_FALSE(steam_lobby_create(4));
    const uint64_t some_lobby = CSteamID(9001u, k_EChatInstanceFlagLobby, k_EUniversePublic, k_EAccountTypeChat).ConvertToUint64();
    TEST_ASSERT_TRUE(steam_lobby_id_valid(some_lobby));
    TEST_ASSERT_FALSE(steam_lobby_join(some_lobby));
    for (uint32_t i = 0; i < filled; i++) {
        TEST_ASSERT_TRUE(steam_platform_internal_cancel_call(base + i));
    }
    TEST_ASSERT_NULL(wait_for(STEAM_LOBBY_EVENT_CREATED, 2.0));
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    create_lobby();
}

/* The lobby's callbacks, fed raw as Steam would deliver them, reach the events they should. */
void test_the_lobbys_callbacks_turn_into_events(void) {
    const uint64_t lobby = create_lobby();
    const uint64_t member = CSteamID(424242u, k_unSteamUserDefaultInstance, k_EUniversePublic, k_EAccountTypeIndividual).ConvertToUint64();
    const uint64_t other_lobby = CSteamID(9001u, k_EChatInstanceFlagLobby, k_EUniversePublic, k_EAccountTypeChat).ConvertToUint64();
    TEST_ASSERT_TRUE(steam_lobby_member_valid(member) && steam_lobby_id_valid(other_lobby));
    s_events.clear();
    pull();
    s_events.clear();
    auto feed = [](const auto &raw) { TEST_ASSERT_TRUE(steam_platform_internal_feed(std::decay_t<decltype(raw)>::k_iCallback, &raw, sizeof raw)); };
    auto next = [](steam_lobby_event_t *out) { return steam_lobby_next_event(out); };
    steam_lobby_event_t event;

    feed(LobbyDataUpdate_t{lobby, lobby, 1});
    feed(LobbyDataUpdate_t{other_lobby, other_lobby, 1});
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_DATA, event.type);
    TEST_ASSERT_TRUE(event.lobby == lobby);
    TEST_ASSERT_FALSE(next(&event));

    feed(LobbyChatUpdate_t{lobby, member, member, k_EChatMemberStateChangeEntered});
    feed(LobbyChatUpdate_t{lobby, 0, 0, k_EChatMemberStateChangeEntered});
    feed(LobbyChatUpdate_t{other_lobby, member, member, k_EChatMemberStateChangeEntered});
    feed(LobbyChatUpdate_t{lobby, member, member, k_EChatMemberStateChangeDisconnected});
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_MEMBER_JOINED, event.type);
    TEST_ASSERT_TRUE(event.member == member && event.lobby == lobby);
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_MEMBER_LEFT, event.type);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_CHANGE_DROPPED, event.change);
    TEST_ASSERT_FALSE(next(&event)); /* the owner did not change */

    GameLobbyJoinRequested_t invite{};
    invite.m_steamIDLobby = CSteamID(static_cast<uint64>(other_lobby));
    feed(invite);
    invite.m_steamIDLobby = CSteamID(static_cast<uint64>(member));
    feed(invite);
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_JOIN_REQUESTED, event.type);
    TEST_ASSERT_TRUE(event.lobby == other_lobby);
    TEST_ASSERT_FALSE(next(&event));

    /* A join string that fills Steam's buffer with no terminator is refused, not cut short. */
    GameRichPresenceJoinRequested_t join{};
    snprintf(join.m_rgchConnect, sizeof join.m_rgchConnect, "+connect_lobby %llu", static_cast<unsigned long long>(other_lobby));
    feed(join);
    const size_t used = strlen(join.m_rgchConnect);
    memset(join.m_rgchConnect + used, ' ', sizeof join.m_rgchConnect - used);
    feed(join);
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_JOIN_REQUESTED, event.type);
    TEST_ASSERT_TRUE(event.lobby == other_lobby);
    TEST_ASSERT_FALSE(next(&event));

    /* A leave drops what was queued about the lobby left; a join request outlives it. */
    feed(LobbyDataUpdate_t{lobby, lobby, 1});
    invite.m_steamIDLobby = CSteamID(static_cast<uint64>(other_lobby));
    feed(invite);
    feed(LobbyDataUpdate_t{lobby, lobby, 1});
    steam_lobby_leave();
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_JOIN_REQUESTED, event.type);
    TEST_ASSERT_FALSE(next(&event));

    /* Removed by Steam: KICKED names the lobby and the module is out of it. */
    const uint64_t hosted = create_lobby();
    feed(LobbyKicked_t{other_lobby, 0, 1});
    TEST_ASSERT_FALSE(next(&event));
    feed(LobbyKicked_t{hosted, 0, 1});
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_KICKED, event.type);
    TEST_ASSERT_TRUE(event.lobby == hosted);
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    /* Steam itself still has this player in it: the fed kick was not Steam's. */
    SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(hosted)));
}

/* A forget drops the lobby here and leaves the account in it: Steam still counts it a member,
   the lobby's callbacks reach nobody, and entering it again is a plain enter. */
void test_a_forget_keeps_the_account_in_the_lobby(void) {
    const uint64_t lobby = create_lobby();
    steam_lobby_forget();
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    const CSteamID raw(static_cast<uint64>(lobby));
    TEST_ASSERT_EQUAL_INT(1, SteamMatchmaking()->GetNumLobbyMembers(raw));
    const LobbyKicked_t kicked{lobby, 0, 1};
    TEST_ASSERT_TRUE(steam_platform_internal_feed(LobbyKicked_t::k_iCallback, &kicked, sizeof kicked));
    steam_lobby_event_t event;
    TEST_ASSERT_FALSE(steam_lobby_next_event(&event));
    TEST_ASSERT_TRUE(steam_lobby_join(lobby));
    const steam_lobby_event_t *entered = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL(entered);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_OK, entered->enter);
    TEST_ASSERT_TRUE(steam_lobby_current() == lobby);
    /* A forget while an enter is in flight: its answer, when it comes, is dropped. */
    steam_lobby_forget();
    TEST_ASSERT_TRUE(steam_lobby_join(lobby));
    steam_lobby_forget();
    TEST_ASSERT_NULL(wait_for(STEAM_LOBBY_EVENT_ENTERED, 3.0));
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    SteamMatchmaking()->LeaveLobby(raw);
}

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const int started = steam_live::start(steam_live::simulate_no_client(argc, argv));
    if (started != 0) {
        return started;
    }
    live::s_filter_prefix = "STEAM_LOBBY_LIVE";
    UNITY_BEGIN();
    RUN_CASE(test_a_refused_start_starts_again_once_there_is_room);
    if (!steam_lobby_start()) {
        printf("FAIL: steam_lobby_start refused\n");
        steam_platform_stop();
        return 1;
    }
    RUN_CASE(test_a_lobby_is_made_read_entered_by_its_owner_and_gone_once_left);
    RUN_CASE(test_a_leave_while_creating_lets_the_next_create_go);
    RUN_CASE(test_a_full_call_table_asks_steam_nothing);
    RUN_CASE(test_the_lobbys_callbacks_turn_into_events);
    RUN_CASE(test_a_forget_keeps_the_account_in_the_lobby);
    const int failures = UNITY_END();
    steam_platform_stop();
    return failures;
}
