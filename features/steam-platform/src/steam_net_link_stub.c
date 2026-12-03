/* The Steam link in a build without the Steamworks SDK: there is no Steam to open a link on. */

#include "features/steam_platform/steam_net_link.h"

net_link_t *steam_net_link_host_ip(const steam_net_link_config_t *config, const char *address, uint16_t port) {
    (void)config;
    (void)address;
    (void)port;
    return NULL;
}

net_link_t *steam_net_link_join_ip(const steam_net_link_config_t *config, const char *address, uint16_t port) {
    (void)config;
    (void)address;
    (void)port;
    return NULL;
}

net_link_t *steam_net_link_host_p2p(const steam_net_link_config_t *config, int virtual_port) {
    (void)config;
    (void)virtual_port;
    return NULL;
}

net_link_t *steam_net_link_join_p2p(const steam_net_link_config_t *config, uint64_t steam_id, int virtual_port) {
    (void)config;
    (void)steam_id;
    (void)virtual_port;
    return NULL;
}

steam_net_link_route_t steam_net_link_route(const net_link_t *link, net_link_peer_t peer) {
    (void)link;
    (void)peer;
    return STEAM_NET_LINK_ROUTE_NONE;
}

bool steam_net_link_lingering(void) { return false; }

void steam_net_link_set_fake(const steam_net_link_fake_t *send, const steam_net_link_fake_t *recv, float reorder_ms) {
    (void)send;
    (void)recv;
    (void)reorder_ms;
}
