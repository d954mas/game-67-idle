#ifndef FEATURES_STEAM_PLATFORM_STEAM_LOBBY_H
#define FEATURES_STEAM_PLATFORM_STEAM_LOBBY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Steam lobbies, the rules that need no Steam: what a lobby id, a join string, a lobby key and
   value may be, and how Steam's answers read. Everything a lobby, a launch or a friend hands the
   game is untrusted: what does not pass is refused (0 or false), never asserted. */

enum {
    /* k_nMaxLobbyKeyLength. */
    STEAM_LOBBY_KEY_MAX = 255,
    /* Our cap for a value, written or read; the SDK's headers name none. */
    STEAM_LOBBY_VALUE_MAX = 255,
    /* k_cchMaxRichPresenceValueLength, terminator included: the longest join string read. */
    STEAM_LOBBY_CONNECT_MAX = 256,
};

/* A Steam lobby's SteamID: a valid universe, a chat account with the lobby instance flag (what
   CSteamID::IsLobby checks), and a non-zero account. */
bool steam_lobby_id_valid(uint64_t lobby);

/* A lobby member or owner: a valid universe, an individual account, the desktop instance and a
   non-zero account (what CSteamID::IsValid and BIndividualAccount check). */
bool steam_lobby_member_valid(uint64_t member);

/* The lobby a join string names: exactly one `+connect_lobby` token followed by one decimal id
   that passes steam_lobby_id_valid, tokens split by spaces; other tokens are ignored. 0 for
   none, two, a malformed or out-of-range number, or text not terminated within
   STEAM_LOBBY_CONNECT_MAX bytes. Steam passes this string on the command line of a game it
   launches for an invite, through ISteamApps::GetLaunchCommandLine for steam:// launches, and
   in a rich presence join. */
uint64_t steam_lobby_parse_connect(const char *text);

/* The same from a process's arguments: `+connect_lobby` and the id as the next argument, once. */
uint64_t steam_lobby_parse_argv(int argc, const char *const *argv);

/* A key: 1..STEAM_LOBBY_KEY_MAX printable ASCII characters, no space. A value: up to
   STEAM_LOBBY_VALUE_MAX printable ASCII characters, spaces allowed ("" deletes the key). Both
   NULL-safe; anything else is refused before Steam sees it, and a value read back that breaks
   the rule reads as absent. */
bool steam_lobby_key_valid(const char *key);
bool steam_lobby_value_valid(const char *value);

/* How an enter (a JoinLobby answer) reads. */
typedef enum steam_lobby_enter {
    STEAM_LOBBY_ENTER_OK = 0,
    STEAM_LOBBY_ENTER_FULL,
    STEAM_LOBBY_ENTER_GONE,
    STEAM_LOBBY_ENTER_DENIED, /* not allowed, banned, limited account, community ban, blocked either way, clan disabled */
    STEAM_LOBBY_ENTER_ERROR,  /* Steam's own error, or a response this build does not know */
} steam_lobby_enter_t;

/* EChatRoomEnterResponse to steam_lobby_enter_t. Any refusal of a lobby this player already
   owns reads OK: the owner is in it. */
steam_lobby_enter_t steam_lobby_enter_outcome(uint32_t response, bool self_is_owner);

/* How a member's place changed, from LobbyChatUpdate_t's EChatMemberStateChange bits. A change
   that both enters and removes reads as removed. */
typedef enum steam_lobby_change {
    STEAM_LOBBY_CHANGE_NONE = 0,
    STEAM_LOBBY_CHANGE_JOINED,
    STEAM_LOBBY_CHANGE_LEFT,
    STEAM_LOBBY_CHANGE_DROPPED, /* lost its connection to Steam without leaving */
    STEAM_LOBBY_CHANGE_KICKED,  /* kicked or banned */
} steam_lobby_change_t;
steam_lobby_change_t steam_lobby_member_change(uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif
