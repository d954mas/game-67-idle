/* A Steam link and a coop session left at their defaults play together: the link's own timeout
   stays above the session's silence, so coop_session_config_error takes the pair. No Steam: the
   link here carries the settled Steam config's numbers, which is all the check reads. */

#include "features/coop_net/coop_session.h"
#include "features/net_link/net_link_transport.h"
#include "features/steam_platform/steam_net_link.h"
#include "steam_net_link_common.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static net_link_send_result_t no_send(net_link_t *l, net_link_peer_t p, uint8_t lane, uint32_t flags, const void *d, uint32_t n) {
    (void)l, (void)p, (void)lane, (void)flags, (void)d, (void)n;
    return NET_LINK_SEND_NO_PEER;
}
static uint32_t no_poll(net_link_t *l, net_link_event_t *e, uint32_t n) {
    (void)l, (void)e, (void)n;
    return 0;
}
static void no_flush(net_link_t *l) { (void)l; }
static void no_close(net_link_t *l, net_link_peer_t p, uint32_t r) { (void)l, (void)p, (void)r; }
static bool no_stats(const net_link_t *l, net_link_peer_t p, net_link_stats_t *o) {
    (void)l, (void)p, (void)o;
    return false;
}
static uint64_t no_identity(const net_link_t *l, net_link_peer_t p) {
    (void)l, (void)p;
    return 0;
}
static const net_link_ops_t OPS = {no_send, no_poll, no_flush, no_close, no_flush, no_stats, no_identity, NULL};

/* The numbers a Steam link opened with `config` reports (steam_net_link.cpp's open). */
static void steam_like(net_link_t *link, const steam_net_link_config_t *config, bool host) {
    steam_net_link_settings_t s;
    TEST_ASSERT_TRUE(steam_net_link_settle(config, host, &s));
    net_link_init(link, &OPS, s.lanes.count, 1200, s.max_reliable);
    link->reliable_capacity = s.send_buffer;
    link->timeout_s = (float)s.timeout_ms / 1000.0F;
}

static void test_default_steam_and_coop_configs_play_together(void) {
    steam_net_link_config_t config = {.lanes = coop_session_lanes(), .max_peers = 4};
    net_link_t host_link, guest_link;
    steam_like(&host_link, &config, true);
    steam_like(&guest_link, &config, false);
    const coop_session_config_t host = {.link = &host_link, .seats = 4, .tick_hz = 60};
    const coop_session_config_t guest = {.link = &guest_link, .player_key = coop_session_player_key()};
    TEST_ASSERT_NULL(coop_session_config_error(&host, true));
    TEST_ASSERT_NULL(coop_session_config_error(&guest, false));
    TEST_ASSERT_TRUE(guest_link.timeout_s > COOP_SILENCE_TIMEOUT_DEFAULT_S);
}

/* Each window draws its own key once and keeps it, so a reconnect finds its seat. */
static void test_a_window_keeps_one_nonzero_player_key(void) {
    const uint64_t key = coop_session_player_key();
    TEST_ASSERT_TRUE(key != 0);
    TEST_ASSERT_TRUE(key == coop_session_player_key());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_default_steam_and_coop_configs_play_together);
    RUN_TEST(test_a_window_keeps_one_nonzero_player_key);
    return UNITY_END();
}
