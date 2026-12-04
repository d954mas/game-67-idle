#ifndef FEATURES_STEAM_PLATFORM_STEAM_LOBBY_H
#define FEATURES_STEAM_PLATFORM_STEAM_LOBBY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Steam lobbies: one friends-only lobby at a time for this process, its data and members, the
   overlay's invite dialog, the rich presence join string, and the ways a player asks to join (an
   invite or a friend's "Join Game" while running, a launch for one). Everything a lobby, a
   launch or a friend hands the game is untrusted: what does not pass is refused (0 or false),
   never asserted. Without the SDK every lobby call refuses and no event comes; the pure rules
   below and steam_lobby_launch_lobby's argument check still work.

   The lobby decides nothing about who plays: coop-net's coop_lobby.h walks the flow and admits
   players, and the route between them is Steam's (steam_net_link P2P). */

enum {
    /* k_nMaxLobbyKeyLength. */
    STEAM_LOBBY_KEY_MAX = 255,
    /* Our cap for a value, written or read; the SDK's headers name none. */
    STEAM_LOBBY_VALUE_MAX = 255,
    /* k_cchMaxRichPresenceValueLength, terminator included: the longest join string read. */
    STEAM_LOBBY_CONNECT_MAX = 256,
    /* Our cap for a lobby's size; Steam's own limit is not in the SDK's headers. */
    STEAM_LOBBY_MEMBERS_MAX = 16,
};

/* A Steam lobby's SteamID: a valid universe, a chat account with the lobby instance flag (what
   CSteamID::IsLobby checks), and a non-zero account. */
bool steam_lobby_id_valid(uint64_t lobby);

/* A lobby member or owner: a valid universe, an individual account on the desktop instance, and
   a non-zero account. Stricter than CSteamID::BIndividualAccount, which also takes console
   users: those are not Steam friends and never sit in a friends-only lobby. */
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

/* EChatRoomEnterResponse to steam_lobby_enter_t. Taken as Steam gave it: entering the lobby
   this player already owns answers success. */
steam_lobby_enter_t steam_lobby_enter_outcome(uint32_t response);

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

/* After steam_platform_start: listens for the lobby's callbacks and join requests until
   steam_platform_stop, which also leaves the lobby and clears the join presence. False when
   Steam is not ready or the platform's listener or hook table is full, and then nothing of it
   stays: a later call may try again. True again once started. */
bool steam_lobby_start(void);

/* Asks for a friends-only lobby of `max_members` (1..STEAM_LOBBY_MEMBERS_MAX): visible to
   friends and invitees only, and invitees may invite their own friends. The answer is CREATED.
   False (and no event) when not started, already in a lobby, a create or an enter is in flight,
   the size is out of range, or there is no room to hear the answer (the platform's call table is
   full, or four calls a leave abandoned still wait for Steam). */
bool steam_lobby_create(uint32_t max_members);
/* Asks to enter `lobby`; the answer is ENTERED. False (and no event) when not started, the id
   does not pass steam_lobby_id_valid, a create or an enter is in flight, this player is in
   another lobby, or there is no room to hear the answer (as for create). Entering the lobby it
   is already in is allowed, and Steam answers it as it does any enter. */
bool steam_lobby_join(uint64_t lobby);
/* Leaves the lobby and clears the join presence. A create or an enter in flight is abandoned:
   the lobby it brings is left as soon as Steam answers, with no event, and new calls may go at
   once. Every queued event but JOIN_REQUESTED is dropped: they were about the lobby left. Safe
   to call when in none. */
void steam_lobby_leave(void);
/* Drops this process's hold on the lobby as a leave does (state, calls in flight, queued events
   but join requests) without asking Steam to leave it, now, on a late answer or at stop. Steam
   counts an account once in a lobby, however many of its processes entered, and one leaving
   takes the account out for all: a second process of the account forgets instead. Later
   callbacks about the lobby are ignored. */
void steam_lobby_forget(void);

/* The lobby this player is in, 0 for none. */
uint64_t steam_lobby_current(void);
/* Its owner as Steam reports it now, 0 when none or not a valid individual. */
uint64_t steam_lobby_owner(void);
/* Up to `capacity` members into `out`, each a valid individual (others are skipped); returns
   how many. */
uint32_t steam_lobby_members(uint64_t *out, uint32_t capacity);

/* Owner only (Steam ignores anyone else's); key and value per steam_lobby_key_valid and
   steam_lobby_value_valid; "" deletes the key. Every member gets a DATA event. */
bool steam_lobby_set_data(const char *key, const char *value);
/* How a read of the lobby's data went. */
typedef enum steam_lobby_read {
    STEAM_LOBBY_READ_NONE = 0, /* not in a lobby, or `key` or `out` refused */
    STEAM_LOBBY_READ_OK,       /* `out` holds the value; "" when unset */
    STEAM_LOBBY_READ_REFUSED,  /* the value breaks steam_lobby_value_valid or does not fit `size` */
} steam_lobby_read_t;
/* The value of `key` into `out`, terminated; "" unless OK. */
steam_lobby_read_t steam_lobby_data(const char *key, char *out, size_t size);

/* Opens the overlay's invite dialog for the current lobby. An invitee that accepts while running
   gets JOIN_REQUESTED; one that is not running is launched with `+connect_lobby <id>`. Needs
   the overlay on the game's window (steam_platform_overlay_ready). */
bool steam_lobby_invite_dialog(void);
/* Rich presence key `connect` = `+connect_lobby <id>` for the current lobby, so a friend's "Join
   Game" lands in it; off deletes the key. */
bool steam_lobby_set_join_presence(bool on);

/* The lobby this process was launched to join: `+connect_lobby <id>` in its arguments, else in
   ISteamApps::GetLaunchCommandLine. 0 for none. */
uint64_t steam_lobby_launch_lobby(int argc, const char *const *argv);

typedef enum steam_lobby_event_type {
    STEAM_LOBBY_EVENT_CREATED = 1,     /* ok, result: Steam's EResult; lobby when ok */
    STEAM_LOBBY_EVENT_ENTERED,         /* lobby, enter, member: the owner when OK, result: Steam's EChatRoomEnterResponse */
    STEAM_LOBBY_EVENT_DATA,            /* the lobby's data changed: read it with steam_lobby_data */
    STEAM_LOBBY_EVENT_MEMBER_JOINED,   /* member */
    STEAM_LOBBY_EVENT_MEMBER_LEFT,     /* member, change: left, dropped or kicked */
    STEAM_LOBBY_EVENT_OWNER,           /* member: the new owner, 0 for none */
    STEAM_LOBBY_EVENT_KICKED,          /* this player is out of the lobby by Steam's or the owner's doing */
    STEAM_LOBBY_EVENT_JOIN_REQUESTED,  /* lobby: an invite accepted, or a friend's "Join Game", while running */
} steam_lobby_event_type_t;

typedef struct steam_lobby_event {
    steam_lobby_event_type_t type;
    uint64_t lobby; /* the lobby it is about: for a join request the one asked for, else the one this player was in */
    uint64_t member;
    bool ok;
    steam_lobby_enter_t enter;
    steam_lobby_change_t change;
    int result; /* for logs */
} steam_lobby_event_t;

/* The next event collected by steam_platform_run_frame; false (and `out` zeroed) when none
   waits. At most 16 wait;
   when full the oldest is dropped. */
bool steam_lobby_next_event(steam_lobby_event_t *out);

#ifdef __cplusplus
}
#endif

#endif
