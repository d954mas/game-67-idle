/* Lobbies live on the developer's Steam client as Spacewar (480), on one account, end to end as
   far as one account goes: a friends-only lobby, its data, the owner entering it again, a lobby
   gone once left; then coop-net's flow over it, the card checked before any dial, a P2P
   self-dial admitted by lobby membership, and a coop session's handshake on that link. What
   needs a second account (an invite accepted, another member's join and leave, an owner
   change) is in the README's list for the two-account run. SteamIDs are never printed. */

/* coop-net's headers are C without C++ guards. */
extern "C" {
#include "features/coop_net/coop_lobby.h"
#include "features/coop_net/coop_session.h"
}
#include "features/steam_platform/steam_lobby.h"
#include "features/steam_platform/steam_net_link.h"
#include "features/steam_platform/steam_platform.h"
#include "steam_live.hpp"
#include "steam_live_p2p.hpp"
#include "steam_net_link_harness.hpp"
#include "unity.h"

#include <cstdio>
#include <cstring>
#include <vector>

void setUp(void) { steam_live::case_began(); }
void tearDown(void) {
    steam_lobby_leave();
    steam_live::pass(0.1);
    steam_live::case_ended(Unity.CurrentTestName);
}

namespace {

using live::side;
using live::tick_until;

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

uint64_t create_lobby() {
    TEST_ASSERT_TRUE(steam_lobby_create(4));
    const steam_lobby_event_t *created = wait_for(STEAM_LOBBY_EVENT_CREATED, 20.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(created, "no CREATED within 20 s");
    printf("created: ok %d, EResult %d\n", created->ok ? 1 : 0, created->result);
    TEST_ASSERT_TRUE(created->ok);
    TEST_ASSERT_TRUE(steam_lobby_id_valid(created->lobby));
    return created->lobby;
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

/* The host's admission: lobby members now, or admitted earlier in this run. */
coop_lobby_admitted_t s_admitted;

uint32_t admit_member(void *, uint64_t steam_id) {
    uint64_t members[STEAM_LOBBY_MEMBERS_MAX];
    const uint32_t count = steam_lobby_members(members, STEAM_LOBBY_MEMBERS_MAX);
    return coop_lobby_admit(&s_admitted, steam_id, members, count);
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

void test_a_lobby_is_made_read_entered_by_its_owner_and_gone_once_left(void) {
    TEST_ASSERT_FALSE(steam_lobby_create(0));
    TEST_ASSERT_FALSE(steam_lobby_create(STEAM_LOBBY_MEMBERS_MAX + 1));
    const uint64_t lobby = create_lobby();
    const uint64_t self = steam_platform_user();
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
    TEST_ASSERT_TRUE(steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read));
    TEST_ASSERT_EQUAL_STRING(card, read);
    TEST_ASSERT_TRUE(steam_lobby_data("unset", read, sizeof read));
    TEST_ASSERT_EQUAL_STRING("", read);
    char small[4];
    TEST_ASSERT_FALSE(steam_lobby_data(COOP_LOBBY_CARD_KEY, small, sizeof small));
    TEST_ASSERT_EQUAL_STRING("", small);
    TEST_ASSERT_FALSE(steam_lobby_set_data("a key", "x"));
    char long_value[STEAM_LOBBY_VALUE_MAX + 2];
    memset(long_value, 'v', sizeof long_value - 1);
    long_value[sizeof long_value - 1] = '\0';
    TEST_ASSERT_FALSE(steam_lobby_set_data("long", long_value));
    const bool data_event = wait_for(STEAM_LOBBY_EVENT_DATA, 2.0) != nullptr;
    printf("own data change heard as DATA: %s\n", data_event ? "yes" : "no");

    TEST_ASSERT_TRUE(steam_lobby_set_join_presence(true));
    TEST_ASSERT_TRUE(steam_lobby_invite_dialog());
    TEST_ASSERT_TRUE(steam_lobby_set_join_presence(false));
    char id[32];
    snprintf(id, sizeof id, "%llu", static_cast<unsigned long long>(lobby));
    const char *argv[] = {"game", "+connect_lobby", id};
    TEST_ASSERT_TRUE(steam_lobby_launch_lobby(3, argv) == lobby);

    /* The owner enters its own lobby again, as a guest of one account does. */
    TEST_ASSERT_TRUE(steam_lobby_join(lobby));
    TEST_ASSERT_FALSE(steam_lobby_join(lobby));
    const steam_lobby_event_t *again = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(again, "no ENTERED within 20 s");
    printf("owner enters its own lobby: Steam answered EChatRoomEnterResponse %d, read %s\n", again->result, enter_name(again->enter));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_OK, again->enter);
    TEST_ASSERT_TRUE(again->member == self);
    TEST_ASSERT_TRUE(steam_lobby_current() == lobby);

    steam_lobby_leave();
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
    TEST_ASSERT_EQUAL_UINT32(0, steam_lobby_members(members, 4));
    TEST_ASSERT_TRUE(steam_lobby_owner() == 0);
    steam_live::pass(1.0);
    TEST_ASSERT_TRUE(steam_lobby_join(lobby));
    const steam_lobby_event_t *gone = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(gone, "no ENTERED within 20 s");
    printf("the left, empty lobby: Steam answered EChatRoomEnterResponse %d, read %s\n", gone->result, enter_name(gone->enter));
    TEST_ASSERT_EQUAL(STEAM_LOBBY_ENTER_GONE, gone->enter);
    TEST_ASSERT_TRUE(steam_lobby_current() == 0);
}

/* A guest of one account: the flow on its own lobby, the card, the admitted self-dial and the
   session's handshake. Then the seat held after the lobby is left, and a new run's refusal. */
void test_the_flow_reaches_the_room_over_an_admitted_self_dial(void) {
    coop_lobby_admitted_clear(&s_admitted);
    coop_lobby_flow_t host_flow, guest_flow;
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&host_flow, nullptr));
    TEST_ASSERT_TRUE(coop_lobby_flow_init(&guest_flow, nullptr));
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
    coop_session_t *host = coop_session_host(&host_session);
    TEST_ASSERT_NOT_NULL(host);

    /* The guest's way in starts from the join string a launch or a friend's join hands it. */
    char connect[64];
    snprintf(connect, sizeof connect, "+connect_lobby %llu", static_cast<unsigned long long>(lobby));
    now = steam_live::now_s();
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_ENTER, coop_lobby_flow_join(&guest_flow, steam_lobby_parse_connect(connect), now));
    TEST_ASSERT_TRUE(steam_lobby_join(coop_lobby_flow_lobby(&guest_flow)));
    const steam_lobby_event_t *entered = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
    TEST_ASSERT_NOT_NULL(entered);
    coop_lobby_flow_entered(&guest_flow, entered_of(entered->enter), entered->member, steam_live::now_s());
    TEST_ASSERT_EQUAL(COOP_LOBBY_CHECKING, coop_lobby_flow_state(&guest_flow));
    char read[STEAM_LOBBY_VALUE_MAX + 1];
    TEST_ASSERT_TRUE(steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read));
    TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_DIAL, coop_lobby_flow_card(&guest_flow, read, KEY));
    TEST_ASSERT_TRUE(coop_lobby_flow_host_id(&guest_flow) == steam_platform_user());

    steam_net_link_config_t guest_config = session_link_config();
    net_link_t *guest_link = steam_net_link_join_p2p(&guest_config, coop_lobby_flow_host_id(&guest_flow), port);
    TEST_ASSERT_NOT_NULL(guest_link);
    coop_session_config_t guest_session{};
    guest_session.link = guest_link;
    guest_session.build_key = KEY;
    guest_session.player_key = 2;
    guest_session.tick_hz = 60;
    guest_session.silence_timeout_s = 5.0F;
    coop_session_t *guest = coop_session_join(&guest_session);
    TEST_ASSERT_NOT_NULL(guest);

    bool welcomed = false, joined = false;
    uint32_t closed = 0;
    const double began = steam_live::now_s();
    steam_live::pass_until(20.0, [&] {
        const double t = steam_live::now_s();
        coop_event_t event;
        coop_session_set_time(host, t);
        while (coop_session_poll(host, &event)) {
            joined = joined || (event.type == COOP_EVENT_SEAT_JOINED && event.player_key == 2);
        }
        coop_session_end_tick(host);
        coop_session_set_time(guest, t);
        while (coop_session_poll(guest, &event)) {
            welcomed = welcomed || event.type == COOP_EVENT_WELCOME;
            closed = event.type == COOP_EVENT_CLOSED ? event.reason : closed;
        }
        coop_session_end_tick(guest);
        /* The session hides the link's CONNECTED; its WELCOME comes after it. */
        if (welcomed && coop_lobby_flow_state(&guest_flow) == COOP_LOBBY_DIALING) {
            coop_lobby_flow_connected(&guest_flow);
            coop_lobby_flow_seated(&guest_flow);
        }
        return (welcomed && joined) || closed != 0;
    });
    printf("lobby to seat over the self-dial: %.2f s, closed %u\n", steam_live::now_s() - began, closed);
    TEST_ASSERT_EQUAL_UINT32(0, closed);
    TEST_ASSERT_TRUE(welcomed && joined);
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(&guest_flow));
    TEST_ASSERT_EQUAL_UINT32(1, s_admitted.count);
    coop_session_destroy(guest);
    net_link_destroy(guest_link);
    coop_session_destroy(host);

    /* Left the lobby: no members, but the seat is held for the run. */
    steam_lobby_leave();
    uint64_t none[4] = {};
    TEST_ASSERT_EQUAL_UINT32(0, steam_lobby_members(none, 4));
    side back;
    back.link = steam_net_link_join_p2p(&guest_config, steam_platform_user(), port);
    side host_side;
    host_side.link = host_link;
    TEST_ASSERT_TRUE(tick_until({&host_side, &back}, 16.0, [&] { return back.count(NET_LINK_EVENT_CONNECTED) + back.count(NET_LINK_EVENT_DISCONNECTED) > 0; }));
    TEST_ASSERT_EQUAL_size_t(1, back.count(NET_LINK_EVENT_CONNECTED));
    TEST_ASSERT_EQUAL_INT(STEAM_NET_LINK_ROUTE_LOCAL, steam_net_link_route(back.link, back.peer()));
    back.destroy();

    /* A new run: nobody is held and nobody is a member, so the same dial is refused. */
    coop_lobby_admitted_clear(&s_admitted);
    coop_lobby_flow_t refused_flow;
    coop_lobby_flow_init(&refused_flow, nullptr);
    coop_lobby_flow_join(&refused_flow, lobby, 0.0);
    coop_lobby_flow_entered(&refused_flow, COOP_LOBBY_ENTERED_OK, steam_platform_user(), 0.0);
    coop_lobby_flow_card(&refused_flow, card, KEY);
    side stranger;
    stranger.link = steam_net_link_join_p2p(&guest_config, steam_platform_user(), port);
    TEST_ASSERT_TRUE(tick_until({&host_side, &stranger}, 16.0, [&] { return stranger.count(NET_LINK_EVENT_CONNECTED) + stranger.count(NET_LINK_EVENT_DISCONNECTED) > 0; }));
    TEST_ASSERT_EQUAL_size_t(0, stranger.count(NET_LINK_EVENT_CONNECTED));
    const uint32_t reason = stranger.first(NET_LINK_EVENT_DISCONNECTED)->reason;
    coop_lobby_flow_closed(&refused_flow, reason);
    printf("a stranger reads %u (%s)\n", reason, coop_lobby_end_name(coop_lobby_flow_reason(&refused_flow)));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, coop_lobby_flow_reason(&refused_flow));
    TEST_ASSERT_EQUAL_size_t(1, host_side.count(NET_LINK_EVENT_CONNECTED));
    stranger.destroy();
    host_side.destroy();
}

/* Another build's card ends the flow before any dial: the guest never opens a link. */
void test_another_build_is_refused_before_any_dial(void) {
    create_lobby();
    const uint64_t lobby = steam_lobby_current();
    char card[COOP_LOBBY_CARD_MAX];
    coop_lobby_card_write(card, sizeof card, KEY ^ 1u);
    TEST_ASSERT_TRUE(steam_lobby_set_data(COOP_LOBBY_CARD_KEY, card));
    const struct {
        const char *card;
        uint32_t reason;
    } cases[] = {{card, COOP_CLOSE_BUILD}, {"p99.b0123456789abcdef", COOP_CLOSE_VERSION}, {"p4.junk", COOP_CLOSE_FORMAT}};
    for (const auto &c : cases) {
        TEST_ASSERT_TRUE(steam_lobby_set_data(COOP_LOBBY_CARD_KEY, c.card));
        coop_lobby_flow_t flow;
        coop_lobby_flow_init(&flow, nullptr);
        coop_lobby_flow_join(&flow, lobby, 0.0);
        TEST_ASSERT_TRUE(steam_lobby_join(lobby));
        const steam_lobby_event_t *entered = wait_for(STEAM_LOBBY_EVENT_ENTERED, 20.0);
        TEST_ASSERT_NOT_NULL(entered);
        coop_lobby_flow_entered(&flow, entered_of(entered->enter), entered->member, 0.0);
        char read[STEAM_LOBBY_VALUE_MAX + 1];
        TEST_ASSERT_TRUE(steam_lobby_data(COOP_LOBBY_CARD_KEY, read, sizeof read));
        TEST_ASSERT_EQUAL(COOP_LOBBY_ACT_LEAVE, coop_lobby_flow_card(&flow, read, KEY));
        printf("card %s: %s before any dial\n", c.card == card ? "of another build" : c.card, coop_lobby_end_name(coop_lobby_flow_reason(&flow)));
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
    if (!steam_lobby_start()) {
        printf("FAIL: steam_lobby_start refused\n");
        steam_platform_stop();
        return 1;
    }
    live::s_filter_prefix = "STEAM_LOBBY_LIVE";
    UNITY_BEGIN();
    RUN_CASE(test_a_lobby_is_made_read_entered_by_its_owner_and_gone_once_left);
    RUN_CASE(test_the_flow_reaches_the_room_over_an_admitted_self_dial);
    RUN_CASE(test_another_build_is_refused_before_any_dial);
    const int failures = UNITY_END();
    steam_platform_stop();
    return failures;
}
