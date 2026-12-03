/* Two accounts on two machines over Steam P2P: one runs --host, the other --join with the
   host's SteamID. The guest runs a fixed exchange and prints PASS or FAIL per step and the
   route. Not a CTest test: it needs two Steam accounts. Exit 0 when every step passed, 1 when
   one failed, 2 for a bad command line, 77 without a Steam client.

   This tool prints a full SteamID only on the host's console device, never to stdout, so a
   redirected or captured output holds masked ids only. Steam's own library prints the account's
   id at start (README, "The runtime library"); that is not this tool's to filter. */

#include "features/steam_platform/steam_net_link.h"
#include "steam_live.hpp"
#include "steam_net_link_internal.hpp"

#include <steam/isteamnetworkingutils.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr uint8_t LANES = 3;
constexpr uint32_t LARGE_BYTES = 400000;
constexpr uint32_t UNRELIABLE_BYTES = 200;
constexpr uint32_t CLOSE_CODE = 1500;
constexpr uint8_t ECHO = 'E', CLOSE = 'C';
constexpr int UNRELIABLE_SENT = 50;
constexpr double RELAY_WAIT_S = 30.0;

steam_net_link_config_t config_for(uint32_t max_peers) {
    steam_net_link_config_t config{};
    config.lanes.count = LANES;
    config.lanes.priority[0] = 0;
    config.lanes.priority[1] = 1;
    config.lanes.priority[2] = 1;
    config.max_peers = max_peers;
    config.max_reliable_bytes = LARGE_BYTES + 1;
    config.timeout_s = 10.0F;
    /* The guest's first connect also waits for the relay network and its certificate. */
    config.connect_timeout_s = 30.0F;
    return config;
}

std::string masked(uint64_t id) {
    char digits[32];
    snprintf(digits, sizeof digits, "%llu", static_cast<unsigned long long>(id));
    std::string text = digits;
    for (size_t i = 0; i + 4 < text.size(); i++) {
        text[i] = '*';
    }
    return text;
}

/* True when the line reached the console device: stdout may be a file or a pipe. */
bool write_console_only(const char *line) {
#ifdef _WIN32
    HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (console == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const DWORD length = static_cast<DWORD>(strlen(line));
    const bool ok = WriteConsoleA(console, line, length, &written, nullptr) != 0 && written == length;
    CloseHandle(console);
    return ok;
#else
    FILE *tty = fopen("/dev/tty", "w");
    if (tty == nullptr) {
        return false;
    }
    const bool ok = fputs(line, tty) >= 0;
    return fclose(tty) == 0 && ok;
#endif
}

const char *route_name(steam_net_link_route_t route) {
    switch (route) {
    case STEAM_NET_LINK_ROUTE_DIRECT:
        return "direct";
    case STEAM_NET_LINK_ROUTE_RELAYED:
        return "relay";
    case STEAM_NET_LINK_ROUTE_LOCAL:
        return "local";
    default:
        return "none";
    }
}

const char *availability_name(ESteamNetworkingAvailability a) {
    switch (a) {
    case k_ESteamNetworkingAvailability_CannotTry:
        return "cannot try";
    case k_ESteamNetworkingAvailability_Failed:
        return "failed";
    case k_ESteamNetworkingAvailability_Previously:
        return "lost";
    case k_ESteamNetworkingAvailability_Retrying:
        return "retrying";
    case k_ESteamNetworkingAvailability_NeverTried:
        return "never tried";
    case k_ESteamNetworkingAvailability_Waiting:
        return "waiting";
    case k_ESteamNetworkingAvailability_Attempting:
        return "attempting";
    case k_ESteamNetworkingAvailability_Current:
        return "ready";
    default:
        return "unknown";
    }
}

/* The host's own wait for the relay network, asking again as the link's guest does. */
bool wait_relay() {
    const double began = steam_live::now_s();
    SteamNetworkingUtils()->InitRelayNetworkAccess();
    SteamNetworkingMicroseconds asked = SteamNetworkingUtils()->GetLocalTimestamp();
    ESteamNetworkingAvailability status = SteamNetworkingUtils()->GetRelayNetworkStatus(nullptr);
    while (status != k_ESteamNetworkingAvailability_Current && status != k_ESteamNetworkingAvailability_CannotTry && steam_live::now_s() - began < RELAY_WAIT_S) {
        steam_live::pass(0.05);
        status = SteamNetworkingUtils()->GetRelayNetworkStatus(nullptr);
        const SteamNetworkingMicroseconds now = SteamNetworkingUtils()->GetLocalTimestamp();
        if (steam_net_link_relay_retry_due(status, now, asked)) {
            SteamNetworkingUtils()->InitRelayNetworkAccess();
            asked = now;
        }
    }
    printf("relay network: %s after %.1f s\n", availability_name(status), steam_live::now_s() - began);
    return status == k_ESteamNetworkingAvailability_Current;
}

// #region host

int run_host(int virtual_port, double seconds) {
    const steam_net_link_config_t config = config_for(4);
    net_link_t *host = steam_net_link_host_p2p(&config, virtual_port);
    if (host == nullptr) {
        printf("FAIL: could not host on virtual port %d\n", virtual_port);
        return 1;
    }
    if (!wait_relay()) {
        printf("FAIL: the relay network is not usable, so this host does not serve\n");
        net_link_destroy(host);
        return 1;
    }
    const uint64_t self = steam_platform_user();
    printf("hosting as %s on virtual port %d\n", masked(self).c_str(), virtual_port);
    char line[128];
    if (virtual_port != 0) {
        snprintf(line, sizeof line, "copy for the guest:  --join %llu --port %d\r\n", static_cast<unsigned long long>(self), virtual_port);
    } else {
        snprintf(line, sizeof line, "copy for the guest:  --join %llu\r\n", static_cast<unsigned long long>(self));
    }
    if (!write_console_only(line)) {
        printf("no console attached: run this in a console window to see the SteamID for the guest\n");
    }
    printf("serving for %.0f s; close this window to stop\n", seconds);
    const double end = steam_live::now_s() + seconds;
    net_link_event_t events[64];
    while (steam_live::now_s() < end) {
        steam_live::pass(0.01);
        uint32_t n = 0;
        while ((n = net_link_poll(host, events, 64)) > 0) {
            for (uint32_t i = 0; i < n; i++) {
                const net_link_event_t &e = events[i];
                if (e.type == NET_LINK_EVENT_CONNECTED) {
                    printf("guest %s connected, route %s\n", masked(e.identity).c_str(), route_name(steam_net_link_route(host, e.peer)));
                } else if (e.type == NET_LINK_EVENT_DISCONNECTED) {
                    printf("guest %s left, reason %u\n", masked(e.identity).c_str(), e.reason);
                } else if (e.size > 0 && e.data[0] == CLOSE) {
                    net_link_close(host, e.peer, CLOSE_CODE);
                } else if (e.size > 0 && e.data[0] == ECHO) {
                    const net_link_send_result_t sent = net_link_send(host, e.peer, e.lane, e.reliable ? NET_LINK_SEND_RELIABLE : 0, e.data, e.size);
                    if (sent != NET_LINK_SEND_OK && e.reliable) {
                        printf("echo of %u bytes on lane %u answered %d\n", e.size, e.lane, static_cast<int>(sent));
                    }
                }
            }
        }
        net_link_flush(host);
    }
    net_link_destroy(host);
    steam_live::pass_until(10.0, [] { return !steam_net_link_lingering(); });
    return 0;
}

// #endregion

// #region guest

std::vector<uint8_t> pattern(uint32_t size, uint8_t seed) {
    std::vector<uint8_t> data(size);
    data[0] = ECHO;
    for (uint32_t i = 1; i < size; i++) {
        data[i] = static_cast<uint8_t>(i * 31U + seed);
    }
    return data;
}

struct guest {
    net_link_t *link = nullptr;
    net_link_peer_t peer = NET_LINK_PEER_NONE;
    uint64_t identity = 0;
    bool gone = false;
    uint32_t reason = 0;
    std::vector<std::vector<uint8_t>> reliable[LANES];
    int unreliable_good = 0;
    int unreliable_bad = 0;
};

void take(guest &g, const net_link_event_t &e) {
    if (e.type == NET_LINK_EVENT_CONNECTED) {
        g.peer = e.peer;
        g.identity = e.identity;
    } else if (e.type == NET_LINK_EVENT_DISCONNECTED) {
        g.gone = true;
        g.reason = e.reason;
    } else if (e.reliable && e.lane < LANES) {
        g.reliable[e.lane].emplace_back(e.data, e.data + e.size);
    } else if (!e.reliable) {
        /* Each unreliable message carries its own lane in its pattern. */
        const bool good = e.lane < LANES && std::vector<uint8_t>(e.data, e.data + e.size) == pattern(UNRELIABLE_BYTES, e.lane);
        (good ? g.unreliable_good : g.unreliable_bad)++;
    }
}

void pump(guest &g, double seconds) {
    const double end = steam_live::now_s() + seconds;
    net_link_event_t events[64];
    do {
        steam_live::pass(0.01);
        uint32_t n = 0;
        while ((n = net_link_poll(g.link, events, 64)) > 0) {
            for (uint32_t i = 0; i < n; i++) {
                take(g, events[i]);
            }
        }
        net_link_flush(g.link);
    } while (steam_live::now_s() < end);
}

template <typename Done> bool pump_until(guest &g, double limit_s, Done done) {
    const double end = steam_live::now_s() + limit_s;
    while (steam_live::now_s() < end && !done()) {
        pump(g, 0.0);
    }
    return done();
}

int s_failures;

void step(bool ok, const char *name, const char *detail) {
    printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", name, detail[0] != '\0' ? ": " : "", detail);
    s_failures += ok ? 0 : 1;
}

/* Every route read while connected must be one, and with --relay the relay. */
void check_route(guest &g, bool relay, const char *when) {
    const steam_net_link_route_t route = steam_net_link_route(g.link, g.peer);
    char detail[96];
    snprintf(detail, sizeof detail, "%s at %s%s", route_name(route), when, relay ? ", relay forced" : "");
    step(route != STEAM_NET_LINK_ROUTE_NONE && (!relay || route == STEAM_NET_LINK_ROUTE_RELAYED), "route", detail);
}

bool send(guest &g, uint8_t lane, bool reliable, const std::vector<uint8_t> &data) {
    return net_link_send(g.link, g.peer, lane, reliable ? NET_LINK_SEND_RELIABLE : 0, data.data(), static_cast<uint32_t>(data.size())) == NET_LINK_SEND_OK;
}

int run_join(uint64_t host_id, int virtual_port, bool relay, double watch_s) {
    char detail[160];
    const steam_net_link_config_t config = config_for(1);
    guest g;
    g.link = steam_net_link_join_p2p(&config, host_id, virtual_port);
    step(g.link != nullptr, "open", g.link != nullptr ? "" : "join_p2p answered NULL");
    if (g.link == nullptr) {
        return 1;
    }
    const double began = steam_live::now_s();
    const bool connected = pump_until(g, 35.0, [&] { return g.peer != NET_LINK_PEER_NONE || g.gone; }) && !g.gone;
    if (connected) {
        snprintf(detail, sizeof detail, "after %.1f s", steam_live::now_s() - began);
    } else {
        snprintf(detail, sizeof detail, "reason %u after %.1f s", g.reason, steam_live::now_s() - began);
    }
    step(connected, "connect", detail);
    if (!connected) {
        net_link_destroy(g.link);
        return 1;
    }
    check_route(g, relay, "connect");
    step(g.identity == host_id, "host identity", g.identity == host_id ? "" : masked(g.identity).c_str());

    bool sent = true;
    for (uint8_t lane = 0; lane < LANES; lane++) {
        sent = send(g, lane, true, pattern(64, lane)) && sent;
    }
    const bool echoed = pump_until(g, 10.0, [&] {
        for (const auto &lane : g.reliable) {
            if (lane.empty()) {
                return false;
            }
        }
        return true;
    });
    bool same = echoed;
    for (uint8_t lane = 0; lane < LANES && same; lane++) {
        same = g.reliable[lane].front() == pattern(64, lane);
    }
    step(sent && same, "reliable on every lane, both ways", "");

    int unreliable_sent = 0;
    for (int i = 0; i < UNRELIABLE_SENT; i++) {
        const uint8_t lane = static_cast<uint8_t>(i % LANES);
        unreliable_sent += send(g, lane, false, pattern(UNRELIABLE_BYTES, lane)) ? 1 : 0;
        pump(g, 0.02);
    }
    pump(g, 1.0);
    snprintf(detail, sizeof detail, "%d of %d came back whole on their lane, %d wrong", g.unreliable_good, unreliable_sent, g.unreliable_bad);
    step(g.unreliable_good > 0 && g.unreliable_bad == 0, "unreliable, both ways", detail);

    for (auto &lane : g.reliable) {
        lane.clear();
    }
    const std::vector<uint8_t> large = pattern(LARGE_BYTES, 99);
    const double large_began = steam_live::now_s();
    const bool large_sent = send(g, 1, true, large);
    const bool large_back = large_sent && pump_until(g, 30.0, [&] { return !g.reliable[1].empty() || g.gone; }) && !g.gone;
    snprintf(detail, sizeof detail, "%u bytes there and back in %.1f s", LARGE_BYTES, steam_live::now_s() - large_began);
    step(large_back && g.reliable[1].front() == large, "large reliable message", detail);

    net_link_stats_t stats{};
    const bool measured = pump_until(g, 10.0, [&] { return net_link_stats(g.link, g.peer, &stats) && stats.ping_ms >= 0.0F && stats.quality >= 0.0F; });
    snprintf(detail, sizeof detail, "ping %.0f ms, quality %.2f, queue %u reliable / %u unreliable bytes", static_cast<double>(stats.ping_ms), static_cast<double>(stats.quality),
             stats.pending_reliable_bytes, stats.pending_unreliable_bytes);
    step(measured, "stats", detail);
    check_route(g, relay, "stats");

    if (watch_s > 0.0) {
        /* For the host-restart check: the lead closes the host's window and starts it again;
           this prints what the old guest reads and when. */
        printf("watching for %.0f s: close the host now, and start it again if you like\n", watch_s);
        const double watch_began = steam_live::now_s();
        double next_line = watch_began;
        while (!g.gone && steam_live::now_s() - watch_began < watch_s) {
            pump(g, 0.1);
            if (!g.gone && steam_live::now_s() >= next_line) {
                send(g, 0, false, pattern(UNRELIABLE_BYTES, 0));
                const bool have = net_link_stats(g.link, g.peer, &stats);
                printf("  %.0f s: connected, route %s, ping %.0f ms\n", steam_live::now_s() - watch_began, route_name(steam_net_link_route(g.link, g.peer)),
                       have ? static_cast<double>(stats.ping_ms) : -1.0);
                next_line += 2.0;
            }
        }
        printf("  %.1f s: %s, reason %u\n", steam_live::now_s() - watch_began, g.gone ? "disconnected" : "still connected", g.reason);
        net_link_destroy(g.link);
        printf("%s: %d step(s) failed\n", s_failures == 0 ? "PASS" : "FAIL", s_failures);
        return s_failures == 0 ? 0 : 1;
    }

    const std::vector<uint8_t> close_request{CLOSE};
    const bool asked = send(g, 0, true, close_request);
    const bool closed = asked && pump_until(g, 15.0, [&] { return g.gone; });
    snprintf(detail, sizeof detail, "reason %u, expected %u", g.reason, CLOSE_CODE);
    step(closed && g.reason == CLOSE_CODE, "host closes with an app code", detail);

    net_link_destroy(g.link);
    printf("%s: %d step(s) failed\n", s_failures == 0 ? "PASS" : "FAIL", s_failures);
    return s_failures == 0 ? 0 : 1;
}

// #endregion

// #region command line

/* The whole token is a decimal number in [lo, hi]: no sign, no space, nothing after it. */
bool parse_number(const char *text, unsigned long long lo, unsigned long long hi, unsigned long long *out) {
    if (text == nullptr || text[0] < '0' || text[0] > '9') {
        return false;
    }
    errno = 0;
    char *end = nullptr;
    const unsigned long long value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < lo || value > hi) {
        return false;
    }
    *out = value;
    return true;
}

struct options {
    bool host = false;
    bool join = false;
    bool relay = false;
    bool port_set = false, seconds_set = false, watch_set = false;
    uint64_t host_id = 0;
    int port = 0;
    double seconds = 600.0;
    double watch = 0.0;
};

bool parse(int argc, char **argv, options *o) {
    for (int i = 1; i < argc; i++) {
        const std::string arg = argv[i];
        const char *value = i + 1 < argc ? argv[i + 1] : nullptr;
        unsigned long long n = 0;
        if (arg == "--host" && !o->host) {
            o->host = true;
        } else if (arg == "--relay" && !o->relay) {
            o->relay = true;
        } else if (arg == "--join" && !o->join && parse_number(value, 1, UINT64_MAX, &n) && steam_net_link_steam_id_valid(n)) {
            o->join = true;
            o->host_id = n;
            i++;
        } else if (arg == "--port" && !o->port_set && parse_number(value, 0, STEAM_NET_LINK_VIRTUAL_PORT_MAX, &n)) {
            o->port_set = true;
            o->port = static_cast<int>(n);
            i++;
        } else if (arg == "--seconds" && !o->seconds_set && parse_number(value, 1, 86400, &n)) {
            o->seconds_set = true;
            o->seconds = static_cast<double>(n);
            i++;
        } else if (arg == "--watch" && !o->watch_set && parse_number(value, 1, 3600, &n)) {
            o->watch_set = true;
            o->watch = static_cast<double>(n);
            i++;
        } else {
            /* Never the values: a SteamID typed in the wrong place would land in a log. */
            printf("argument %d is not understood, or its value is missing, out of range or repeats a flag\n", i);
            return false;
        }
    }
    if (o->host == o->join) {
        printf("give exactly one of --host and --join\n");
        return false;
    }
    if (o->host && (o->relay || o->watch_set)) {
        printf("--relay and --watch belong to --join\n");
        return false;
    }
    if (o->join && o->seconds_set) {
        printf("--seconds belongs to --host\n");
        return false;
    }
    return true;
}

int usage() {
    printf("usage: steam_net_link_p2p_check --host [--port N] [--seconds S]\n"
           "       steam_net_link_p2p_check --join <steamid> [--port N] [--relay] [--watch S]\n"
           "  --port     virtual port 0..%d, the same on both sides (default 0)\n"
           "  --seconds  how long the host serves, 1..86400 (default 600)\n"
           "  --relay    leave ICE out on this side, so Steam can only relay (a test hook); fails\n"
           "             unless the route reads relay\n"
           "  --watch    after the exchange stay connected for S seconds, 1..3600, and print what\n"
           "             happens\n",
           STEAM_NET_LINK_VIRTUAL_PORT_MAX);
    return 2;
}

// #endregion

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    options o;
    if (!parse(argc, argv, &o)) {
        return usage();
    }
    const int started = steam_live::start();
    if (started != 0) {
        return started;
    }
    if (!steam_net_link::test_force_relay(o.relay)) {
        printf("FAIL: the relay hook could not be set\n");
        steam_platform_stop();
        return 1;
    }
    const int result = o.host ? run_host(o.port, o.seconds) : run_join(o.host_id, o.port, o.relay, o.watch);
    steam_platform_stop();
    return result;
}
