/* Lobbies in a build without the Steamworks SDK: Steam never starts, so every call refuses. */

#include "features/steam_platform/steam_lobby.h"

#include <string.h>

bool steam_lobby_start(void) { return false; }

bool steam_lobby_create(uint32_t max_members) {
    (void)max_members;
    return false;
}

bool steam_lobby_join(uint64_t lobby) {
    (void)lobby;
    return false;
}

void steam_lobby_leave(void) {}
void steam_lobby_forget(void) {}

uint64_t steam_lobby_current(void) { return 0; }

uint64_t steam_lobby_owner(void) { return 0; }

uint32_t steam_lobby_members(uint64_t *out, uint32_t capacity) {
    (void)out;
    (void)capacity;
    return 0;
}

bool steam_lobby_set_data(const char *key, const char *value) {
    (void)key;
    (void)value;
    return false;
}

steam_lobby_read_t steam_lobby_data(const char *key, char *out, size_t size) {
    (void)key;
    if (out != NULL && size > 0) {
        out[0] = '\0';
    }
    return STEAM_LOBBY_READ_NONE;
}

bool steam_lobby_invite_dialog(void) { return false; }

bool steam_lobby_set_join_presence(bool on) {
    (void)on;
    return false;
}

uint64_t steam_lobby_launch_lobby(int argc, const char *const *argv) { return steam_lobby_parse_argv(argc, argv); }

bool steam_lobby_next_event(steam_lobby_event_t *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    return false;
}
