#ifndef FEATURES_STEAM_COOP_LOBBY_STEAM_COOP_LOBBY_H
#define FEATURES_STEAM_COOP_LOBBY_STEAM_COOP_LOBBY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "features/coop_net/coop_lobby.h"
#include "features/coop_net/coop_session.h"
#include "features/steam_platform/steam_lobby.h"
#include "features/steam_platform/steam_net_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* coop-net's lobby flow (coop_lobby.h) on a Steam lobby (steam_lobby.h). The binding makes every
   lobby call the flow asks for, feeds Steam's answers and events back, and hands the game what
   it acts on: HOSTING, DIAL, IN_ROOM, ENDED and the join requests Steam passes on. The link and
   the session stay the game's: it opens them on DIAL (steam_coop_lobby_open_guest_link, then
   coop_session_join or body_sync_coop_create on that link) and reports what its session says
   (steam_coop_lobby_seated at WELCOME, steam_coop_lobby_closed at its close).

   A lobby event never ends a run a player sits in: a seated guest ends only by its session or
   its own leave, and a host's session is never touched, so an ENDED host has lost its lobby, not
   its run. Lobby data is untrusted and never names an address: a guest dials the lobby's owner
   over P2P, or 127.0.0.1 when the game set dial_local_port from an explicit flag.

   One tick: steam_platform_run_frame; steam_coop_lobby_update; steam_coop_lobby_next_event until
   false. Nothing calls back but the transport's admission (steam_coop_lobby_admit). */

/* The lobby calls the binding makes. NULL in the config: steam_lobby.h and steam_platform_user.
   A test or a double of the service gives its own; every function is required. */
typedef struct steam_coop_lobby_service {
    void *user;
    bool (*create)(void *user, uint32_t max_members);
    bool (*join)(void *user, uint64_t lobby);
    void (*leave)(void *user);
    bool (*set_data)(void *user, const char *key, const char *value);
    steam_lobby_read_t (*data)(void *user, const char *key, char *out, size_t size);
    uint32_t (*members)(void *user, uint64_t *out, uint32_t capacity);
    bool (*set_join_presence)(void *user, bool on);
    bool (*next_event)(void *user, steam_lobby_event_t *out);
    uint64_t (*self)(void *user);
} steam_coop_lobby_service_t;

typedef struct steam_coop_lobby_config {
    /* The session's build_key: the card a host writes and a guest checks before it dials. */
    uint64_t build_key;
    /* Host: the lobby's size, normally the session's seats. 1..STEAM_LOBBY_MEMBERS_MAX; zero: 4. */
    uint32_t max_members;
    /* P2P: the port a host listens on and a guest dials. 0..STEAM_NET_LINK_VIRTUAL_PORT_MAX. */
    int virtual_port;
    /* Timeouts and the admission grace; dial_own_lobby for one-account runs. */
    coop_lobby_flow_config_t flow;
    /* Development only, from an explicit flag (steam_coop_lobby_parse_dial_local): nonzero, a
       host listens on 127.0.0.1:<port> and a guest dials it over IP instead of the owner over
       P2P. The card check and the whole lobby flow still run. Two windows on one PC are one
       account, so it also sets flow.dial_own_lobby. */
    uint16_t dial_local_port;
    const steam_coop_lobby_service_t *service;
} steam_coop_lobby_config_t;

typedef struct steam_coop_lobby steam_coop_lobby_t;

/* NULL when the config is out of range or memory is short. */
steam_coop_lobby_t *steam_coop_lobby_create(const steam_coop_lobby_config_t *config);
/* Leaves the lobby if a flow runs; the game's link and session stay as they are. */
void steam_coop_lobby_destroy(steam_coop_lobby_t *binding);

/* Starts a flow from idle or ended; false (and nothing changes) while one runs: a join request
   in the middle of a run is the game's to show. A refused lobby call ends the flow at once,
   and that ENDED is the next event. `lobby` as Steam handed it: a JOIN_REQUESTED event, or
   steam_lobby_launch_lobby for a launch. */
bool steam_coop_lobby_host(steam_coop_lobby_t *binding, double now);
bool steam_coop_lobby_join(steam_coop_lobby_t *binding, uint64_t lobby, double now);
/* This player stops: a guest leaves the room, a host closes its lobby (its run is its own).
   ENDED with LEFT or HOST_LEFT follows. */
void steam_coop_lobby_leave(steam_coop_lobby_t *binding);

/* Steam's lobby events and the flow's deadlines. */
void steam_coop_lobby_update(steam_coop_lobby_t *binding, double now);

typedef enum steam_coop_lobby_event_type {
    /* Host: the lobby exists, its card is written and friends' "Join Game" lands in it: the
       invite dialog (steam_lobby_invite_dialog) works now. */
    STEAM_COOP_LOBBY_EVENT_HOSTING = 1,
    /* Guest: open a guest link (steam_coop_lobby_open_guest_link) and a session on it. A DIAL
       after a reported close is a redial inside the admission grace: the game destroyed the
       refused link and session when it reported the close. */
    STEAM_COOP_LOBBY_EVENT_DIAL,
    /* Guest: seated in the host's session. */
    STEAM_COOP_LOBBY_EVENT_IN_ROOM,
    /* The flow is over (reason, coop_lobby_end_name). A guest closes its link and session if it
       still has them; a host's run goes on, and steam_coop_lobby_host opens a new lobby. */
    STEAM_COOP_LOBBY_EVENT_ENDED,
    /* Steam asks to join `lobby`: an invite accepted or a friend's "Join Game". Never followed by
       itself: outside a run the game calls steam_coop_lobby_join; in one it asks the player. */
    STEAM_COOP_LOBBY_EVENT_JOIN_REQUESTED,
} steam_coop_lobby_event_type_t;

typedef struct steam_coop_lobby_event {
    steam_coop_lobby_event_type_t type;
    uint64_t lobby;
    uint32_t reason; /* ENDED */
} steam_coop_lobby_event_t;

/* The next event; false (and `out` zeroed) when none waits. At most 32 wait; the oldest goes. */
bool steam_coop_lobby_next_event(steam_coop_lobby_t *binding, steam_coop_lobby_event_t *out);

/* Host: the link guests reach, P2P on virtual_port or IP on 127.0.0.1:dial_local_port, with
   steam_coop_lobby_admit as its admission whatever `config` says. Any time, with or without a
   lobby: a solo run may open its room later. NULL as the steam_net_link open is. */
net_link_t *steam_coop_lobby_open_host_link(steam_coop_lobby_t *binding, const steam_net_link_config_t *config);
/* Where the guest link of the waiting DIAL goes, as Unreal's resolved connect string names it:
   the lobby's owner over P2P, or 127.0.0.1 with dial_local_port. False outside such a DIAL. */
typedef struct steam_coop_lobby_target {
    uint64_t steam_id;   /* P2P: the lobby's owner; 0 with a local port */
    int virtual_port;    /* P2P */
    uint16_t local_port; /* nonzero: IP to 127.0.0.1:local_port */
} steam_coop_lobby_target_t;
bool steam_coop_lobby_dial_target(const steam_coop_lobby_t *binding, steam_coop_lobby_target_t *out);
/* Guest, once per DIAL: the link to that target. NULL outside a DIAL waiting for its link;
   NULL when Steam refuses the open, and then the flow ends with TRANSPORT. */
net_link_t *steam_coop_lobby_open_guest_link(steam_coop_lobby_t *binding, const steam_net_link_config_t *config);

/* Guest: the session's WELCOME. */
void steam_coop_lobby_seated(steam_coop_lobby_t *binding);
/* Guest: the session or its link closed with `reason`. The game destroys both after reporting. */
void steam_coop_lobby_closed(steam_coop_lobby_t *binding, uint32_t reason, double now);

/* Host: the session whose held seats admission honours (coop_session_holds); NULL before the
   game destroys it. */
void steam_coop_lobby_set_session(steam_coop_lobby_t *binding, const coop_session_t *host);
/* steam_net_link_config_t.admit with the binding as admit_user: lobby members now, or a player
   the session holds (coop_lobby_admit). */
uint32_t steam_coop_lobby_admit(void *binding, uint64_t steam_id);

/* The flow, for its state, lobby, reason and the owner a guest dials. */
const coop_lobby_flow_t *steam_coop_lobby_flow(const steam_coop_lobby_t *binding);

/* The development override from a process's arguments: `--dial-local 127.0.0.1:<port>`, once,
   port 1..65535 in plain decimal. 0 for none, two, or anything else. */
uint16_t steam_coop_lobby_parse_dial_local(int argc, const char *const *argv);

#ifdef __cplusplus
}
#endif

#endif
