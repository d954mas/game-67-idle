#ifndef FEATURES_STEAM_PLATFORM_TESTS_STEAM_LIVE_P2P_HPP
#define FEATURES_STEAM_PLATFORM_TESTS_STEAM_LIVE_P2P_HPP

/* What the live P2P runs share: virtual ports apart per test, and the wait for the relay network
   with the link's own retry rule. */

#include "steam_live.hpp"
#include "steam_net_link_closes.h"

#include <steam/isteamnetworkingutils.h>

namespace steam_live {

/* Virtual ports belong to the account, so they get blocks like the UDP ports: 200 per test in
   100..899, moved by STEAM_LIVE_PORT_SHIFT, wrapping inside that range. `i` is 0..199. */
inline int virtual_port(block which, int i) {
    const int shift = atoi(env("STEAM_LIVE_PORT_SHIFT").c_str());
    return 100 + ((shift + static_cast<int>(which) * 200 + i) % 800 + 800) % 800;
}

inline const char *availability_name(ESteamNetworkingAvailability a) {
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

/* Asks for the relay network and waits for it, asking again after a failure as a waiting guest
   does; "cannot try" ends the wait at once. Answers the last status. */
inline ESteamNetworkingAvailability wait_relay(double limit_s) {
    const double began = now_s();
    SteamNetworkingUtils()->InitRelayNetworkAccess();
    SteamNetworkingMicroseconds asked = SteamNetworkingUtils()->GetLocalTimestamp();
    ESteamNetworkingAvailability status = SteamNetworkingUtils()->GetRelayNetworkStatus(nullptr);
    while (status != k_ESteamNetworkingAvailability_Current && status != k_ESteamNetworkingAvailability_CannotTry && now_s() - began < limit_s) {
        pass(0.05);
        status = SteamNetworkingUtils()->GetRelayNetworkStatus(nullptr);
        const SteamNetworkingMicroseconds now = SteamNetworkingUtils()->GetLocalTimestamp();
        if (steam_net_link_relay_retry_due(status, now, asked)) {
            SteamNetworkingUtils()->InitRelayNetworkAccess();
            asked = now;
        }
    }
    printf("relay network: %s after %.1f s\n", availability_name(status), now_s() - began);
    return status;
}

} // namespace steam_live

#endif
