/* The binding live on the developer's Steam client as Spacewar (480), on one account: a host's
   lobby and card, a guest of the same process reaching the room over an admitted P2P self-dial,
   a KICKED at the seated run that loses the host's lobby and ends neither session, the seat held after
   the lobby is gone and a stranger refused once it is freed, other builds refused before any
   dial; then two windows of the account, the second launched with `+connect_lobby` and
   `--dial-local`, reaching the room over 127.0.0.1 through the lobby flow, and the host keeping
   its lobby when that window quits. SteamIDs are never printed. */

#include "steam_coop_lobby_internal.h"
#include "steam_live.hpp"
#include "steam_live_p2p.hpp"
#include "steam_net_link_harness.hpp"
#include "unity.h"

#include <steam/isteammatchmaking.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <type_traits>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

void setUp(void) { steam_live::case_began(); }
void tearDown(void) {
    steam_lobby_leave();
    steam_live::pass(0.1);
    steam_live::case_ended(Unity.CurrentTestName);
}

namespace {

constexpr uint64_t KEY = 0x0123456789ABCDEFull;

uint64_t self_id() { return steam_platform_user(); }

/* One process, two bindings, one Steam lobby module: each binding reads its own copy of the
   module's events. */
struct tee {
    std::deque<steam_lobby_event_t> events;
    steam_coop_lobby_service_t service;
};
tee s_tees[2];

void tee_pull() {
    steam_lobby_event_t event;
    while (steam_lobby_next_event(&event)) {
        for (tee &t : s_tees) {
            t.events.push_back(event);
        }
    }
}

/* `leaves` false: a guest whose end must not take the process out of the host's lobby. */
const steam_coop_lobby_service_t *tee_service(int i, bool leaves) {
    tee &t = s_tees[i];
    t.events.clear();
    t.service.user = &t;
    t.service.create = [](void *, uint32_t n) { return steam_lobby_create(n); };
    t.service.join = [](void *, uint64_t lobby) { return steam_lobby_join(lobby); };
    t.service.leave = leaves ? +[](void *) { steam_lobby_leave(); } : +[](void *) {};
    t.service.forget = leaves ? +[](void *) { steam_lobby_forget(); } : +[](void *) {};
    t.service.set_data = [](void *, const char *key, const char *value) { return steam_lobby_set_data(key, value); };
    t.service.data = [](void *, const char *key, char *out, size_t size) { return steam_lobby_data(key, out, size); };
    t.service.members = [](void *, uint64_t *out, uint32_t capacity) { return steam_lobby_members(out, capacity); };
    t.service.set_join_presence = [](void *, bool on) { return steam_lobby_set_join_presence(on); };
    t.service.next_event = [](void *user, steam_lobby_event_t *out) {
        tee *me = static_cast<tee *>(user);
        if (me->events.empty()) {
            return false;
        }
        *out = me->events.front();
        me->events.pop_front();
        return true;
    };
    t.service.self = [](void *) { return steam_platform_user(); };
    return &t.service;
}

struct side {
    steam_coop_lobby_t *binding = nullptr;
    std::deque<steam_coop_lobby_event_t> got;

    void update() {
        steam_coop_lobby_update(binding, steam_live::now_s());
        steam_coop_lobby_event_t e;
        while (steam_coop_lobby_next_event(binding, &e)) {
            got.push_back(e);
        }
    }
    /* The first event of `type` taken so far, and everything before it dropped. */
    bool take(steam_coop_lobby_event_type_t type, steam_coop_lobby_event_t *out = nullptr) {
        while (!got.empty()) {
            const steam_coop_lobby_event_t e = got.front();
            got.pop_front();
            if (e.type == type) {
                if (out != nullptr) {
                    *out = e;
                }
                return true;
            }
        }
        return false;
    }
    bool has(steam_coop_lobby_event_type_t type) const {
        for (const steam_coop_lobby_event_t &e : got) {
            if (e.type == type) {
                return true;
            }
        }
        return false;
    }
};

steam_coop_lobby_t *binding_of(int tee_index, int virtual_port, bool own_lobby, uint16_t dial_local_port, bool leaves = true) {
    steam_coop_lobby_config_t config{};
    config.build_key = KEY;
    config.max_members = 4;
    config.virtual_port = virtual_port;
    config.flow.dial_own_lobby = own_lobby;
    config.dial_local_port = dial_local_port;
    steam_coop_lobby_t *b = tee_index >= 0 ? steam_coop_lobby_create_with_service(&config, tee_service(tee_index, leaves)) : steam_coop_lobby_create(&config);
    TEST_ASSERT_NOT_NULL(b);
    return b;
}

steam_net_link_config_t session_link_config() {
    steam_net_link_config_t config{};
    config.lanes = coop_session_lanes();
    config.max_peers = 4;
    config.timeout_s = 10.0F;
    config.connect_timeout_s = 15.0F;
    return config;
}

coop_session_t *host_session_on(net_link_t *link) {
    coop_session_config_t config{};
    config.link = link;
    config.seats = 2;
    config.build_key = KEY;
    config.tick_hz = 60;
    config.silence_timeout_s = 5.0F;
    config.keep_seats = true;
    return coop_session_host(&config);
}

coop_session_t *guest_session_on(net_link_t *link, uint64_t player_key) {
    coop_session_config_t config{};
    config.link = link;
    config.build_key = KEY;
    config.player_key = player_key;
    config.tick_hz = 60;
    config.silence_timeout_s = 5.0F;
    return coop_session_join(&config);
}

struct duo {
    coop_session_t *host = nullptr;
    coop_session_t *guest = nullptr;
    bool welcomed = false;
    bool joined = false;
    bool left_kept = false;
    uint32_t closed = 0;
};

void pump(duo &d) {
    const double t = steam_live::now_s();
    coop_event_t event;
    coop_session_set_time(d.host, t);
    while (coop_session_poll(d.host, &event)) {
        d.joined = d.joined || event.type == COOP_EVENT_SEAT_JOINED;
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

const char *event_name(steam_coop_lobby_event_type_t type) {
    switch (type) {
    case STEAM_COOP_LOBBY_EVENT_HOSTING: return "HOSTING";
    case STEAM_COOP_LOBBY_EVENT_LOBBY_LOST: return "LOBBY_LOST";
    case STEAM_COOP_LOBBY_EVENT_DIAL: return "DIAL";
    case STEAM_COOP_LOBBY_EVENT_IN_ROOM: return "IN_ROOM";
    case STEAM_COOP_LOBBY_EVENT_ENDED: return "ENDED";
    case STEAM_COOP_LOBBY_EVENT_JOIN_REQUESTED: return "JOIN_REQUESTED";
    }
    return "?";
}

int virtual_port_of(int i) { return steam_live::virtual_port(steam_live::BLOCK_PROBE, 170 + i); }

/* One process: the host's binding and a guest's of the same account on one lobby, the guest's
   way in from the join string, the card, a P2P self-dial admitted by the binding as a member, the
   session's handshake. A KICKED at the seated run ends the host's lobby, not the run; the seat is
   then held with no lobby at all, and refused to a stranger once the game frees it. */
void test_the_binding_reaches_the_room_and_a_kick_closes_no_seated_run(void) {
    const int port = virtual_port_of(0);
    side host, guest;
    host.binding = binding_of(0, port, false, 0);
    guest.binding = binding_of(1, port, true, 0);
    auto frame = [&] {
        tee_pull();
        host.update();
        guest.update();
    };
    TEST_ASSERT_TRUE(steam_coop_lobby_host(host.binding, steam_live::now_s()));
    TEST_ASSERT_TRUE(steam_live::pass_until(20.0, [&] {
        frame();
        return host.has(STEAM_COOP_LOBBY_EVENT_HOSTING) || host.has(STEAM_COOP_LOBBY_EVENT_LOBBY_LOST);
    }));
    steam_coop_lobby_event_t hosting{};
    TEST_ASSERT_TRUE(host.take(STEAM_COOP_LOBBY_EVENT_HOSTING, &hosting));
    const uint64_t lobby = hosting.lobby;
    TEST_ASSERT_TRUE(steam_lobby_current() == lobby);
    char card[COOP_LOBBY_CARD_READ_MAX];
    TEST_ASSERT_EQUAL(STEAM_LOBBY_READ_OK, steam_lobby_data(COOP_LOBBY_CARD_KEY, card, sizeof card));
    TEST_ASSERT_EQUAL_UINT32(0, coop_lobby_card_check(card, KEY));

    duo d;
    const steam_net_link_config_t host_config = session_link_config();
    net_link_t *host_link = steam_coop_lobby_open_host_link(host.binding, &host_config);
    TEST_ASSERT_NOT_NULL(host_link);
    d.host = host_session_on(host_link);
    TEST_ASSERT_NOT_NULL(d.host);
    steam_coop_lobby_set_session(host.binding, d.host);

    char connect[64];
    snprintf(connect, sizeof connect, "+connect_lobby %llu", static_cast<unsigned long long>(lobby));
    TEST_ASSERT_TRUE(steam_coop_lobby_join(guest.binding, steam_lobby_parse_connect(connect), steam_live::now_s()));
    TEST_ASSERT_TRUE(steam_live::pass_until(20.0, [&] {
        frame();
        return guest.has(STEAM_COOP_LOBBY_EVENT_DIAL) || guest.has(STEAM_COOP_LOBBY_EVENT_ENDED);
    }));
    TEST_ASSERT_TRUE(guest.take(STEAM_COOP_LOBBY_EVENT_DIAL));
    steam_coop_lobby_target_t target{};
    TEST_ASSERT_TRUE(steam_coop_lobby_dial_target(guest.binding, &target));
    TEST_ASSERT_TRUE(target.steam_id == self_id() && target.virtual_port == port && target.local_port == 0);
    const steam_net_link_config_t guest_config = session_link_config();
    net_link_t *guest_link = steam_coop_lobby_open_guest_link(guest.binding, &guest_config);
    TEST_ASSERT_NOT_NULL(guest_link);
    d.guest = guest_session_on(guest_link, 2);
    TEST_ASSERT_NOT_NULL(d.guest);
    const double dialed = steam_live::now_s();
    steam_live::pass_until(20.0, [&] {
        frame();
        pump(d);
        if (d.welcomed) {
            steam_coop_lobby_seated(guest.binding);
        }
        return (d.welcomed && d.joined) || d.closed != 0;
    });
    printf("dial to seat over the self-dial: %.2f s, closed %u\n", steam_live::now_s() - dialed, d.closed);
    TEST_ASSERT_EQUAL_UINT32(0, d.closed);
    frame();
    TEST_ASSERT_TRUE(guest.take(STEAM_COOP_LOBBY_EVENT_IN_ROOM));

    /* Steam's KICKED and a member's leave, fed raw while the guest sits: the host loses its
       lobby, the guest's flow and both sessions go on. */
    const uint64_t member = CSteamID(424242u, k_unSteamUserDefaultInstance, k_EUniversePublic, k_EAccountTypeIndividual).ConvertToUint64();
    auto feed = [](const auto &raw) { TEST_ASSERT_TRUE(steam_platform_internal_feed(std::decay_t<decltype(raw)>::k_iCallback, &raw, sizeof raw)); };
    feed(LobbyChatUpdate_t{lobby, member, member, k_EChatMemberStateChangeEntered});
    feed(LobbyChatUpdate_t{lobby, member, member, k_EChatMemberStateChangeLeft});
    feed(LobbyKicked_t{lobby, 0, 1});
    steam_live::pass_until(3.0, [&] {
        frame();
        pump(d);
        return false;
    });
    steam_coop_lobby_event_t ended{};
    TEST_ASSERT_TRUE(host.take(STEAM_COOP_LOBBY_EVENT_LOBBY_LOST, &ended));
    TEST_ASSERT_FALSE(host.has(STEAM_COOP_LOBBY_EVENT_ENDED));
    printf("a kick at the seated run: host %s, guest %s, sessions closed %u\n", coop_lobby_end_name(ended.reason),
           coop_lobby_state_name(coop_lobby_flow_state(steam_coop_lobby_flow(guest.binding))), d.closed);
    TEST_ASSERT_EQUAL_UINT32(COOP_LOBBY_END_KICKED, ended.reason);
    TEST_ASSERT_FALSE(guest.has(STEAM_COOP_LOBBY_EVENT_ENDED));
    TEST_ASSERT_EQUAL(COOP_LOBBY_IN_ROOM, coop_lobby_flow_state(steam_coop_lobby_flow(guest.binding)));
    TEST_ASSERT_EQUAL_UINT32(0, d.closed);
    TEST_ASSERT_TRUE(coop_session_seated(d.host, 1));
    /* Steam itself still has this player in the lobby: the fed kick was not Steam's. */
    SteamMatchmaking()->LeaveLobby(CSteamID(static_cast<uint64>(lobby)));

    /* The player drops; with no lobby left the held seat alone admits it back. */
    steam_coop_lobby_leave(guest.binding);
    guest.update();
    TEST_ASSERT_TRUE(guest.take(STEAM_COOP_LOBBY_EVENT_ENDED, &ended));
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_LEFT, ended.reason);
    coop_session_destroy(d.guest);
    net_link_destroy(guest_link);
    d.guest = nullptr;
    steam_live::pass_until(15.0, [&] {
        pump(d);
        return d.left_kept;
    });
    TEST_ASSERT_TRUE(d.left_kept);
    uint64_t none[4] = {};
    TEST_ASSERT_EQUAL_UINT32(0, steam_lobby_members(none, 4));
    net_link_t *back_link = steam_net_link_join_p2p(&guest_config, self_id(), port);
    TEST_ASSERT_NOT_NULL(back_link);
    d.guest = guest_session_on(back_link, 2);
    d.welcomed = d.joined = false;
    steam_live::pass_until(20.0, [&] {
        pump(d);
        return (d.welcomed && d.joined) || d.closed != 0;
    });
    printf("back to the held seat: closed %u\n", d.closed);
    TEST_ASSERT_EQUAL_UINT32(0, d.closed);
    TEST_ASSERT_TRUE(d.welcomed && d.joined);
    coop_session_destroy(d.guest);
    net_link_destroy(back_link);
    d.guest = nullptr;
    d.left_kept = false;
    steam_live::pass_until(15.0, [&] {
        pump(d);
        return d.left_kept;
    });

    /* The game frees the seat: no member, no held seat, and the binding's admission refuses. */
    TEST_ASSERT_TRUE(coop_session_free_seat(d.host, 1));
    net_link_t *stranger_link = steam_net_link_join_p2p(&guest_config, self_id(), port);
    TEST_ASSERT_NOT_NULL(stranger_link);
    d.guest = guest_session_on(stranger_link, 2);
    d.welcomed = d.joined = false;
    d.closed = 0;
    steam_live::pass_until(20.0, [&] {
        pump(d);
        return d.welcomed || d.closed != 0;
    });
    printf("a stranger reads %u (%s)\n", d.closed, coop_lobby_end_name(d.closed));
    TEST_ASSERT_FALSE(d.welcomed);
    TEST_ASSERT_EQUAL_UINT32(COOP_CLOSE_NOT_INVITED, d.closed);
    coop_session_destroy(d.guest);
    net_link_destroy(stranger_link);
    steam_coop_lobby_set_session(host.binding, nullptr);
    coop_session_destroy(d.host);
    net_link_destroy(host_link);
    steam_coop_lobby_destroy(guest.binding);
    steam_coop_lobby_destroy(host.binding);
}

/* Another build's card ends the guest's flow before any dial. */
void test_another_build_is_refused_before_any_dial(void) {
    side host;
    host.binding = binding_of(0, virtual_port_of(1), false, 0);
    TEST_ASSERT_TRUE(steam_coop_lobby_host(host.binding, steam_live::now_s()));
    TEST_ASSERT_TRUE(steam_live::pass_until(20.0, [&] {
        tee_pull();
        host.update();
        return host.has(STEAM_COOP_LOBBY_EVENT_HOSTING);
    }));
    const uint64_t lobby = steam_lobby_current();
    char other[COOP_LOBBY_CARD_MAX];
    coop_lobby_card_write(other, sizeof other, KEY ^ 1u);
    char junk[32];
    snprintf(junk, sizeof junk, "p%u.junk", static_cast<unsigned>(COOP_SESSION_PROTOCOL));
    char later[COOP_LOBBY_CARD_READ_MAX];
    const int n = snprintf(later, sizeof later, "p%u.", static_cast<unsigned>(COOP_SESSION_PROTOCOL) + 1u);
    memset(later + n, 'x', 200);
    later[n + 200] = '\0';
    const struct {
        const char *card;
        const char *name;
        uint32_t reason;
    } cases[] = {{other, "of another build", COOP_CLOSE_BUILD}, {later, "of a later protocol, 200 bytes on", COOP_CLOSE_VERSION}, {junk, "that does not parse", COOP_CLOSE_FORMAT}, {"a\x01z", "with a control byte", COOP_CLOSE_FORMAT}};
    for (const auto &c : cases) {
        TEST_ASSERT_TRUE(SteamMatchmaking()->SetLobbyData(CSteamID(static_cast<uint64>(lobby)), COOP_LOBBY_CARD_KEY, c.card));
        side guest;
        guest.binding = binding_of(1, virtual_port_of(1), true, 0, false);
        TEST_ASSERT_TRUE(steam_coop_lobby_join(guest.binding, lobby, steam_live::now_s()));
        steam_live::pass_until(20.0, [&] {
            tee_pull();
            guest.update();
            return guest.has(STEAM_COOP_LOBBY_EVENT_ENDED) || guest.has(STEAM_COOP_LOBBY_EVENT_DIAL);
        });
        TEST_ASSERT_FALSE(guest.has(STEAM_COOP_LOBBY_EVENT_DIAL));
        steam_coop_lobby_event_t ended{};
        TEST_ASSERT_TRUE(guest.take(STEAM_COOP_LOBBY_EVENT_ENDED, &ended));
        printf("card %s: %s before any dial\n", c.name, coop_lobby_end_name(ended.reason));
        TEST_ASSERT_EQUAL_UINT32(c.reason, ended.reason);
        steam_coop_lobby_destroy(guest.binding);
        TEST_ASSERT_TRUE(steam_lobby_current() == lobby);
    }
    steam_coop_lobby_destroy(host.binding);
}

/* ---- two windows ---- */

#ifdef _WIN32
struct child {
    PROCESS_INFORMATION process{};
};
bool spawn(child *c, const char *arguments) {
    wchar_t exe[1024];
    if (GetModuleFileNameW(nullptr, exe, 1024) == 0) {
        return false;
    }
    wchar_t command[1400];
    swprintf(command, 1400, L"\"%ls\" %hs", exe, arguments);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    return CreateProcessW(exe, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &c->process) != 0;
}
bool running(child *c) { return WaitForSingleObject(c->process.hProcess, 0) == WAIT_TIMEOUT; }
void kill_child(child *c) { TerminateProcess(c->process.hProcess, 9); }
int code_of(child *c) {
    DWORD code = 0;
    GetExitCodeProcess(c->process.hProcess, &code);
    CloseHandle(c->process.hProcess);
    CloseHandle(c->process.hThread);
    return static_cast<int>(code);
}
#else
struct child {
    pid_t pid = -1;
    int status = 0;
    bool done = false;
};
char s_self[4096];
bool spawn(child *c, const char *arguments) {
    char command[4400];
    snprintf(command, sizeof command, "exec \"%s\" %s", s_self, arguments);
    c->pid = fork();
    if (c->pid == 0) {
        execl("/bin/sh", "sh", "-c", command, static_cast<char *>(nullptr));
        _exit(127);
    }
    return c->pid > 0;
}
bool running(child *c) {
    if (!c->done && waitpid(c->pid, &c->status, WNOHANG) == c->pid) {
        c->done = true;
    }
    return !c->done;
}
void kill_child(child *c) { kill(c->pid, SIGKILL); }
int code_of(child *c) {
    while (running(c)) {
        steam_live::pass(0.05);
    }
    return WIFEXITED(c->status) ? WEXITSTATUS(c->status) : 128;
}
#endif

uint16_t local_port() { return static_cast<uint16_t>(steam_live::port_block(steam_live::BLOCK_PROBE) + 190); }

/* The second window: launched by Steam's join string and the explicit flag, it walks the lobby
   flow (enter, card, DIAL) and dials 127.0.0.1, then quits as a player closing the game does. */
int guest_window(int argc, char **argv) {
    if (!steam_lobby_start()) {
        printf("[window 2] steam_lobby_start refused\n");
        return 1;
    }
    const char *const *args = argv;
    steam_coop_lobby_config_t config{};
    config.build_key = KEY;
    config.dial_local_port = steam_coop_lobby_parse_dial_local(argc, args);
    steam_coop_lobby_t *b = steam_coop_lobby_create(&config);
    const uint64_t lobby = steam_lobby_launch_lobby(argc, args);
    if (b == nullptr || config.dial_local_port == 0 || lobby == 0 || !steam_coop_lobby_join(b, lobby, steam_live::now_s())) {
        printf("[window 2] no flow: binding %d, dial-local %u, lobby %d\n", b != nullptr, config.dial_local_port, lobby != 0);
        return 1;
    }
    net_link_t *link = nullptr;
    coop_session_t *session = nullptr;
    bool in_room = false;
    uint32_t ended = 0;
    steam_live::pass_until(30.0, [&] {
        steam_coop_lobby_update(b, steam_live::now_s());
        steam_coop_lobby_event_t e;
        while (steam_coop_lobby_next_event(b, &e)) {
            printf("[window 2] %s, flow %s\n", event_name(e.type), coop_lobby_state_name(coop_lobby_flow_state(steam_coop_lobby_flow(b))));
            if (e.type == STEAM_COOP_LOBBY_EVENT_DIAL) {
                steam_coop_lobby_target_t target{};
                steam_coop_lobby_dial_target(b, &target);
                printf("[window 2] dial target: 127.0.0.1 %s, P2P %s\n", target.local_port != 0 ? "yes" : "no", target.steam_id != 0 ? "yes" : "no");
                const steam_net_link_config_t link_config = session_link_config();
                link = steam_coop_lobby_open_guest_link(b, &link_config);
                session = link != nullptr ? guest_session_on(link, 3) : nullptr;
            } else if (e.type == STEAM_COOP_LOBBY_EVENT_IN_ROOM) {
                in_room = true;
            } else if (e.type == STEAM_COOP_LOBBY_EVENT_ENDED) {
                ended = e.reason;
            }
        }
        if (session != nullptr) {
            coop_event_t event;
            coop_session_set_time(session, steam_live::now_s());
            while (coop_session_poll(session, &event)) {
                if (event.type == COOP_EVENT_WELCOME) {
                    steam_coop_lobby_seated(b);
                } else if (event.type == COOP_EVENT_CLOSED) {
                    steam_coop_lobby_closed(b, event.reason, steam_live::now_s());
                }
            }
            coop_session_end_tick(session);
        }
        return in_room || ended != 0;
    });
    printf("[window 2] in room %s, ended %s\n", in_room ? "yes" : "no", ended != 0 ? coop_lobby_end_name(ended) : "no");
    coop_session_destroy(session);
    if (link != nullptr) {
        net_link_destroy(link);
    }
    steam_live::pass_until(8.0, [] { return !steam_net_link_lingering(); });
    steam_coop_lobby_destroy(b);
    return in_room ? 0 : 1;
}

/* Done when, third item, live: the second window reaches the room over 127.0.0.1 only because
   of its explicit flag, through the same lobby flow and card check the invite path takes. It
   forgets the lobby as it quits, so the account stays in (Steam counts it once) and the host
   keeps its lobby: a second window started after it enters the same lobby and sits again. */
void test_two_windows_reach_the_room_over_dial_local(void) {
    const uint16_t port = local_port();
    side host;
    host.binding = binding_of(-1, 0, false, port);
    TEST_ASSERT_TRUE(steam_coop_lobby_host(host.binding, steam_live::now_s()));
    TEST_ASSERT_TRUE(steam_live::pass_until(20.0, [&] {
        host.update();
        return host.has(STEAM_COOP_LOBBY_EVENT_HOSTING);
    }));
    steam_coop_lobby_event_t hosting{};
    TEST_ASSERT_TRUE(host.take(STEAM_COOP_LOBBY_EVENT_HOSTING, &hosting));
    const steam_net_link_config_t link_config = session_link_config();
    net_link_t *host_link = steam_coop_lobby_open_host_link(host.binding, &link_config);
    TEST_ASSERT_NOT_NULL(host_link);
    duo d;
    d.host = host_session_on(host_link);
    TEST_ASSERT_NOT_NULL(d.host);
    steam_coop_lobby_set_session(host.binding, d.host);

    char arguments[128];
    snprintf(arguments, sizeof arguments, "--window-guest --dial-local 127.0.0.1:%u +connect_lobby %llu", static_cast<unsigned>(port), static_cast<unsigned long long>(hosting.lobby));
    for (int window = 0; window < 2; window++) {
        d.left_kept = false;
        child c;
        TEST_ASSERT_TRUE_MESSAGE(spawn(&c, arguments), "the second window did not start");
        const double began = steam_live::now_s();
        while (running(&c) && steam_live::now_s() - began < 60.0) {
            steam_live::pass(0.01);
            host.update();
            pump(d);
        }
        if (running(&c)) {
            kill_child(&c);
        }
        const int code = code_of(&c);
        steam_live::pass_until(10.0, [&] {
            host.update();
            pump(d);
            return d.left_kept;
        });
        uint64_t members[4];
        const uint32_t count = steam_lobby_members(members, 4);
        const bool self_in = count > 0 && members[0] == self_id();
        printf("window %d exited %d; host: seat joined %s, kept after the quit %s, lobby lost %s, account in it %s\n", window + 2, code, d.joined ? "yes" : "no",
               d.left_kept ? "yes" : "no", host.has(STEAM_COOP_LOBBY_EVENT_LOBBY_LOST) ? "yes" : "no", self_in ? "yes" : "no");
        TEST_ASSERT_EQUAL_INT(0, code);
        TEST_ASSERT_TRUE(d.joined);
        TEST_ASSERT_FALSE(host.has(STEAM_COOP_LOBBY_EVENT_LOBBY_LOST));
        TEST_ASSERT_TRUE(steam_lobby_current() == hosting.lobby);
        TEST_ASSERT_TRUE(self_in);
    }
    TEST_ASSERT_TRUE(coop_session_holds(d.host, self_id()));
    steam_coop_lobby_set_session(host.binding, nullptr);
    coop_session_destroy(d.host);
    net_link_destroy(host_link);
    steam_coop_lobby_destroy(host.binding);
}

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifndef _WIN32
    if (realpath(argv[0], s_self) == nullptr) {
        return 1;
    }
#endif
    const int started = steam_live::start(steam_live::simulate_no_client(argc, argv));
    if (started != 0) {
        return started;
    }
    if (argc > 1 && strcmp(argv[1], "--window-guest") == 0) {
        const int code = guest_window(argc, argv);
        steam_platform_stop();
        return code;
    }
    live::s_filter_prefix = "STEAM_COOP_LOBBY_LIVE";
    UNITY_BEGIN();
    if (!steam_lobby_start()) {
        printf("FAIL: steam_lobby_start refused\n");
        steam_platform_stop();
        return 1;
    }
    RUN_CASE(test_the_binding_reaches_the_room_and_a_kick_closes_no_seated_run);
    RUN_CASE(test_another_build_is_refused_before_any_dial);
    RUN_CASE(test_two_windows_reach_the_room_over_dial_local);
    const int failures = UNITY_END();
    steam_platform_stop();
    return failures;
}
