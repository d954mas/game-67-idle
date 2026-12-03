/* Lobbies live on the developer's Steam client as Spacewar (480), on one account, end to end as
   far as one account goes: a friends-only lobby, its data, the owner entering it again, a lobby
   gone once left, a leave while a create is in flight, a full call table, a refused start that
   starts again, and the lobby's callbacks fed raw; then coop-net's flow over it, the card
   checked before any dial, a P2P self-dial admitted by lobby membership, a coop session's
   handshake on that link, and the seat held after the lobby is left. What needs a second
   account (an invite accepted, another member's join and leave, an owner change, the
   P2P-before-lobby race) is in the README's list for the two-account run. SteamIDs are never
   printed. */

#include "features/coop_net/coop_lobby.h"
#include "features/coop_net/coop_session.h"
#include "features/steam_platform/steam_lobby.h"
#include "features/steam_platform/steam_net_link.h"
#include "features/steam_platform/steam_platform.h"
#include "steam_live.hpp"
#include "steam_live_p2p.hpp"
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


constexpr uint64_t KEY = 0x0123456789ABCDEFull;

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

coop_lobby_entered_t entered_of(steam_lobby_enter_t enter) {
    switch (enter) {
    case STEAM_LOBBY_ENTER_OK: return COOP_LOBBY_ENTERED_OK;
    case STEAM_LOBBY_ENTER_FULL: return COOP_LOBBY_ENTERED_FULL;
    case STEAM_LOBBY_ENTER_GONE: return COOP_LOBBY_ENTERED_GONE;
    case STEAM_LOBBY_ENTER_DENIED: return COOP_LOBBY_ENTERED_DENIED;
    default: return COOP_LOBBY_ENTERED_ERROR;
    }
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

/* The host's admission: lobby members now, or a player its session still holds. */
coop_session_t *s_host;

uint32_t admit_member(void *, uint64_t steam_id) {
    uint64_t members[STEAM_LOBBY_MEMBERS_MAX];
    const uint32_t count = steam_lobby_members(members, STEAM_LOBBY_MEMBERS_MAX);
    return coop_lobby_admit(s_host, steam_id, members, count);
}

steam_net_link_config_t session_link_config() {
    steam_net_link_config_t config{};
    config.lanes = coop_session_lanes();
    config.max_peers = 4;
    config.timeout_s = 10.0F;
    config.connect_timeout_s = 15.0F;
    return config;
}

int port_of(int i) { return steam_live::virtual_port(steam_live::BLOCK_PROBE, 150 + i); }

/* One account dials its own lobby: the opt-in a real guest never takes. */
coop_lobby_flow_t guest_flow_of_one_account() {
    coop_lobby_flow_config_t config{};
    config.dial_own_lobby = true;
    coop_lobby_flow_t flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&flow, &config));
    return flow;
}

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

    char card[COOP_LOBBY_CARD_MAX];
    TEST_ASSERT_TRUE(coop_lobby_card_write(card, sizeof card, KEY) > 0);
    TEST_ASSERT_TRUE(steam_lobby_set_data(COOP_LOBBY_CARD_KEY, card));
    char read[STEAM_LOBBY_VALUE_MAX + 1];
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_OK, steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read));
    TEST_ASSERT_EQUAL_STRING(card, read);
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_OK, steam_lobby_data("unset", read, sizeof read));
    TEST_ASSERT_EQUAL_STRING("", read);
    char small[4];
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_REFUSED, steam_lobby_data(COOP_LOBBY_CARD_KEY, small, sizeof small));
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
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_NONE, steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read));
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

    /* Removed by Steam: KICKED names the lobby, the module is out of it, and a host's flow ends. */
    const uint64_t hosted = create_lobby();
    coop_lobby_flow_t host_flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&host_flow, nullptr));
    coop_lobby_flow_host(&host_flow, 0.0);
    coop_lobby_flow_created(&host_flow, true, hosted);
    feed(LobbyKicked_t{other_lobby, 0, 1});
    TEST_ASSERT_FALSE(next(&event));
    feed(LobbyKicked_t{hosted, 0, 1});
    TEST_ASSERT_TRUE(next(&event));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_EVENT_KICKED, event.type);
    TEST_ASSERT_TRUE(event.lobby == hosted);
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_kicked(&host_flow, event.lobby));
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_KICKED, coop_lobby_flow_reason(&host_flow));
    /* Steam itself still has this player in it: the fed kick was not Steam's. */
    SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(hosted)));
}

struct duo {
    coop_session_t *host;
    coop_session_t *guest;
    bool welcomed;
    bool joined;
    bool left_kept;
    uint32_t closed;
};

void pump(duo &d) {
    const double t = steam_live::now_s();
    coop_event_t event;
    coop_session_set_time(d.host, t);
    while (coop_session_poll(d.host, &event)) {
        d.joined = d.joined || (event.type == COOP_EVENT_SEAT_JOINED && event.player_key == 2);
        d.left_kept = d.left_kept || (event.type == COOP_EVENT_SEAT_LEFT && event.kept);
    }
    coop_session_end_tick(d.host);
    if (d.guest == nullptr) {
        return;
    }
    coop_session_set_time(d.guest, t);
    while (coop_session_poll(d.guest, &event)) {
        d.welcomed = d.welcomed || event.type == COOP_EVENT_WELCOME;
        d.closed = event.type == COOP_EVENT_CLOSED ? event.reason : d.closed;
    }
    coop_session_end_tick(d.guest);
}

coop_session_t *guest_session_on(net_link_t *link) {
    coop_session_config_t config{};
    config.link = link;
    config.build_key = KEY;
    config.player_key = 2;
    config.tick_hz = 60;
    config.silence_timeout_s = 5.0F;
    return coop_session_join(&config);
}

/* A guest of one account: the flow on its own lobby, the card, the admitted self-dial and the
   session's handshake. Then, with the host's session running, the seat held after the player
   and the host both left the lobby, and the dial refused once the game frees it. */
void test_the_flow_reaches_the_room_over_an_admitted_self_dial(void) {
    coop_lobby_flow_t host_flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&host_flow, nullptr));
    coop_lobby_flow_t guest_flow = guest_flow_of_one_account();
    double now = steam_live::now_s();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_CREATE, coop_lobby_flow_host(&host_flow, now));
    const uint64_t lobby = create_lobby();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_WRITE_CARD, coop_lobby_flow_created(&host_flow, true, lobby));
    char card[COOP_LOBBY_CARD_MAX];
    coop_lobby_card_write(card, sizeof card, KEY);
    TEST_ASSERT_TRUE(steam_lobby_set_data(COOP_LOBBY_CARD_KEY, card));
    TEST_ASSERT_TRUE(steam_lobby_set_join_presence(true));

    const int port = port_of(0);
    steam_net_link_config_t host_config = session_link_config();
    host_config.admit = admit_member;
    net_link_t *host_link = steam_net_link_host_p2p(&host_config, port);
    TEST_ASSERT_NOT_NULL(host_link);
    coop_session_config_t host_session{};
    host_session.link = host_link;
    host_session.seats = 2;
    host_session.build_key = KEY;
    host_session.tick_hz = 60;
    host_session.silence_timeout_s = 5.0F;
    host_session.keep_seats = true;
    duo d{};
    d.host = coop_session_host(&host_session);
    TEST_ASSERT_NOT_NULL(d.host);
    s_host = d.host;

    /* The guest's way in starts from the join string a launch or a friend's join hands it. */
    char connect[64];
    snprintf(connect, sizeof connect, "+connect_lobby %llu", static_cast<unsigned long long>(lobby));
    now = steam_live::now_s();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_ENTER, coop_lobby_flow_join(&guest_flow, steam_lobby_parse_connect(connect), now));
    TEST_ASSERT_TRUE(steam_lobby_join(coop_lobby_flow_lobby(&guest_flow)));
    const steam_lobby_event_t *entered = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL(entered);
    coop_lobby_flow_entered(&guest_flow, entered->lobby, entered_of(entered->enter), entered->member, self_id(), steam_live::now_s());
    TEST_ASSERT_EQUAL(COOP_LOBBY_CHECKING, coop_lobby_flow_state(&guest_flow));
    char read[COOP_LOBBY_CARD_READ_MAX];
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_OK, steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_DIAL, coop_lobby_flow_card(&guest_flow, lobby, read, KEY));
    TEST_ASSERT_TRUE(coop_lobby_flow_host_id(&guest_flow) == self_id());

    steam_net_link_config_t guest_config = session_link_config();
    net_link_t *guest_link = steam_net_link_join_p2p(&guest_config, coop_lobby_flow_host_id(&guest_flow), port);
    TEST_ASSERT_NOT_NULL(guest_link);
    d.guest = guest_session_on(guest_link);
    TEST_ASSERT_NOT_NULL(d.guest);
    const double began = steam_live::now_s();
    steam_live::pass_until(20.0, [&] {
        pump(d);
        /* The session hides the link's CONNECTED: its WELCOME seats the flow from DIALING. */
        if (d.welcomed) {
            coop_lobby_flow_seated(&guest_flow);
        }
        return (d.welcomed && d.joined) || d.closed != 0;
    });
    printf("lobby to seat over the self-dial: %.2f s, closed %u\n", steam_live::now_s() - began, d.closed);
    TEST_ASSERT_EQUAL_UINT32(0, d.closed);
    TEST_ASSERT_TRUE(d.welcomed && d.joined);
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&guest_flow));
    TEST_ASSERT_TRUE(coop_session_holds(d.host, self_id()));

    /* The player drops and the host leaves the lobby: no members, but the run holds the seat. */
    coop_session_destroy(d.guest);
    net_link_destroy(guest_link);
    d.guest = nullptr;
    steam_live::pass_until(15.0, [&] {
        pump(d);
        return d.left_kept;
    });
    TEST_ASSERT_TRUE(d.left_kept);
    steam_lobby_leave();
    uint64_t none[4] = {};
    TEST_ASSERT_EQUAL_UINT32(0, steam_lobby_members(none, 4));
    net_link_t *back_link = steam_net_link_join_p2p(&guest_config, self_id(), port);
    TEST_ASSERT_NOT_NULL(back_link);
    d.guest = guest_session_on(back_link);
    d.welcomed = d.joined = false;
    steam_live::pass_until(20.0, [&] {
        pump(d);
        return (d.welcomed && d.joined) || d.closed != 0;
    });
    printf("back to the held seat: closed %u\n", d.closed);
    TEST_ASSERT_EQUAL_UINT32(0, d.closed);
    TEST_ASSERT_TRUE(d.welcomed && d.joined);
    TEST_ASSERT_TRUE(coop_session_seated(d.host, 1));
    coop_session_destroy(d.guest);
    net_link_destroy(back_link);
    d.guest = nullptr;
    d.left_kept = false;
    steam_live::pass_until(15.0, [&] {
        pump(d);
        return d.left_kept;
    });

    /* The game frees the seat: nobody is held and nobody is a member, so the dial is refused,
       and past the flow's admission grace that is final. */
    TEST_ASSERT_TRUE(coop_session_free_seat(d.host, 1));
    TEST_ASSERT_FALSE(coop_session_holds(d.host, self_id()));
    coop_lobby_flow_t refused_flow = guest_flow_of_one_account();
    coop_lobby_flow_join(&refused_flow, lobby, 0.0);
    coop_lobby_flow_entered(&refused_flow, lobby, COOP_LOBBY_ENTERED_OK, self_id(), self_id(), 0.0);
    coop_lobby_flow_card(&refused_flow, lobby, card, KEY);
    net_link_t *stranger_link = steam_net_link_join_p2p(&guest_config, self_id(), port);
    TEST_ASSERT_NOT_NULL(stranger_link);
    d.guest = guest_session_on(stranger_link);
    d.welcomed = d.joined = false;
    d.closed = 0;
    steam_live::pass_until(20.0, [&] {
        pump(d);
        return d.welcomed || d.closed != 0;
    });
    coop_lobby_flow_closed(&refused_flow, d.closed, 1e6);
    printf("a stranger reads %u (%s)\n", d.closed, coop_lobby_end_name(coop_lobby_flow_reason(&refused_flow)));
    TEST_ASSERT_FALSE(d.welcomed || d.joined);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_flow_reason(&refused_flow));
    coop_session_destroy(d.guest);
    net_link_destroy(stranger_link);
    coop_session_destroy(d.host);
    s_host = nullptr;
    net_link_destroy(host_link);
}

/* Another build's card ends the flow before any dial: the guest never opens a link. */
void test_another_build_is_refused_before_any_dial(void) {
    create_lobby();
    const uint64_t lobby = steam_lobby_current();
    char card[COOP_LOBBY_CARD_MAX];
    coop_lobby_card_write(card, sizeof card, KEY ^ 1u);
    char later[COOP_LOBBY_CARD_READ_MAX];
    int n = snprintf(later, sizeof later, "p%u.", static_cast<unsigned>(COOP_SESSION_PROTOCOL) + 1u);
    memset(later + n, 'x', 200);
    later[n + 200] = '\0';
    char junk[32];
    snprintf(junk, sizeof junk, "p%u.junk", static_cast<unsigned>(COOP_SESSION_PROTOCOL));
    const struct {
        const char *card;
        const char *name;
        uint32_t reason;
    } cases[] = {{card, "of another build", COOP_CLOSE_BUILD}, {later, "of a later protocol, 200 bytes on", COOP_CLOSE_VERSION}, {junk, "that does not parse", COOP_CLOSE_FORMAT}, {"a\x01z", "with a control byte", COOP_CLOSE_FORMAT}};
    for (const auto &c : cases) {
        TEST_ASSERT_TRUE(SteamMatchmaking()->SetLobbyData(CSteamID(static_cast<uint64>(lobby)), COOP_LOBBY_CARD_KEY, c.card));
        coop_lobby_flow_t flow = guest_flow_of_one_account();
        coop_lobby_flow_join(&flow, lobby, 0.0);
        TEST_ASSERT_TRUE(steam_lobby_join(lobby));
        const steam_lobby_event_t *entered = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
        TEST_ASSERT_NOT_NULL(entered);
        coop_lobby_flow_entered(&flow, entered->lobby, entered_of(entered->enter), entered->member, self_id(), 0.0);
        char read[COOP_LOBBY_CARD_READ_MAX];
        const steam_lobby_read_t got = steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read);
        TEST_ASSERT_TRUE(got != STEAM_LOBBY_READ_NONE);
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_card(&flow, lobby, got == STEAM_LOBBY_READ_OK ? read : nullptr, KEY));
        printf("card %s: %s before any dial\n", c.name, coop_lobby_end_name(coop_lobby_flow_reason(&flow)));
        TEST_ASSERT_EQUAL_UINT32(c.reason, coop_lobby_flow_reason(&flow));
    }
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
    RUN_CASE(test_the_flow_reaches_the_room_over_an_admitted_self_dial);
    RUN_CASE(test_another_build_is_refused_before_any_dial);
    const int failures = UNITY_END();
    steam_platform_stop();
    return failures;
}
