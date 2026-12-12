#ifndef FEATURES_STEAM_COOP_LOBBY_INTERNAL_H
#define FEATURES_STEAM_COOP_LOBBY_INTERNAL_H

/* Seams for this feature's tests: a double of the lobby service, and where a DIAL goes. */

#include "features/steam_coop_lobby/steam_coop_lobby.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The lobby calls the binding makes; steam_coop_lobby_create uses steam_lobby.h and
   steam_platform_user. Every function is required. */
typedef struct steam_coop_lobby_service {
    void *user;
    bool (*create)(void *user, uint32_t max_members);
    bool (*join)(void *user, uint64_t lobby);
    void (*leave)(void *user);
    void (*forget)(void *user);
    bool (*set_data)(void *user, const char *key, const char *value);
    steam_lobby_read_t (*data)(void *user, const char *key, char *out, size_t size);
    uint32_t (*members)(void *user, uint64_t *out, uint32_t capacity);
    bool (*set_join_presence)(void *user, bool on);
    bool (*next_event)(void *user, steam_lobby_event_t *out);
    uint64_t (*self)(void *user);
} steam_coop_lobby_service_t;

steam_coop_lobby_t *steam_coop_lobby_create_with_service(const steam_coop_lobby_config_t *config, const steam_coop_lobby_service_t *service);

typedef struct steam_coop_lobby_target {
    uint64_t steam_id;   /* P2P: the lobby's owner; 0 with a local port */
    int virtual_port;    /* P2P */
    uint16_t local_port; /* nonzero: IP to 127.0.0.1:local_port */
} steam_coop_lobby_target_t;

/* Where the guest link of the waiting DIAL goes. False outside such a DIAL. */
bool steam_coop_lobby_dial_target(const steam_coop_lobby_t *binding, steam_coop_lobby_target_t *out);

#ifdef __cplusplus
}
#endif

#endif
