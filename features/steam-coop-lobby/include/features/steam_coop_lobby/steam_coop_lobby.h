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
   it acts on: HOSTING and LOBBY_LOST for a host, DIAL, IN_ROOM and ENDED for a guest, and the
   join requests Steam passes on. The link and
   the session stay the game's: it opens them on DIAL (steam_coop_lobby_open_guest_link, then
   coop_session_join or body_sync_coop_create on that link) and reports what its session says
   (steam_coop_lobby_seated at WELCOME, steam_coop_lobby_closed at its close).

   A lobby event never ends a run a player sits in: a seated guest ends only by its session or
   its own leave, and a host's session is never touched: a host has LOBBY_LOST, never ENDED.
   Lobby data is untrusted and never names an address: a guest dials the lobby's owner over P2P,
   or 127.0.0.1 when the game set dial_local_port from an explicit flag.

   One tick: steam_platform_run_frame; steam_coop_lobby_update; steam_coop_lobby_next_event until
   false. Nothing calls back but the transport's admission (steam_coop_lobby_admit).

   Teardown order: a host link from steam_coop_lobby_open_host_link, then the binding, then
   steam_platform_stop. The link calls admission with the binding, and Steam's stop leaves the
   lobby the binding may have only forgotten (dial_local_port). */

typedef struct steam_coop_lobby_config {
    /* The session's build_key: the card a host writes and a guest checks before it dials. */
    uint64_t build_key;
    /* Host: the lobby's size, normally the session's seats. 1..STEAM_LOBBY_MEMBERS_MAX; zero: 4. */
    uint32_t max_members;
    /* P2P: the port a host listens on and a guest dials. 0..STEAM_NET_LINK_VIRTUAL_PORT_MAX. */
    int virtual_port;
    /* Timeouts and the admission grace; dial_own_lobby for one-account runs. */
    coop_lobby_flow_config_t flow;
    /* Development only, from an explicit flag (steam_coop_lobby_parse_dial_local), for two
       windows of one account on one PC. Nonzero: a host listens on 127.0.0.1:<port> instead of
       P2P, and a guest whose lobby this account owns dials it there; a friend's lobby is dialed
       over P2P as always. The card check and the whole lobby flow still run. Steam counts the
       account once in a lobby and one window's leave takes it out for both, so such a guest
       forgets the lobby (steam_lobby_forget) instead of leaving it. Also sets
       flow.dial_own_lobby. */
    uint16_t dial_local_port;
} steam_coop_lobby_config_t;

typedef struct steam_coop_lobby steam_coop_lobby_t;

/* NULL when the config is out of range or memory is short. */
steam_coop_lobby_t *steam_coop_lobby_create(const steam_coop_lobby_config_t *config);
/* Leaves the lobby if a flow runs; the game's session stays as it is. A host link opened with
   this binding is destroyed first (teardown order above). */
void steam_coop_lobby_destroy(steam_coop_lobby_t *binding);

/* Starts a flow from idle or ended; false (and nothing changes) while one runs: a join request
   in the middle of a run is the game's to show. A refused lobby call ends the flow at once,
   and that LOBBY_LOST (host) or ENDED (guest) is the next event. `lobby` as Steam handed it: a JOIN_REQUESTED event, or
   steam_lobby_launch_lobby for a launch. */
bool steam_coop_lobby_host(steam_coop_lobby_t *binding, double now);
bool steam_coop_lobby_join(steam_coop_lobby_t *binding, uint64_t lobby, double now);
/* This player stops: a guest leaves the room (ENDED with LEFT follows), a host closes its lobby
   and keeps its run (LOBBY_LOST with HOST_LEFT follows). */
void steam_coop_lobby_leave(steam_coop_lobby_t *binding);

/* Steam's lobby events and the flow's deadlines. */
void steam_coop_lobby_update(steam_coop_lobby_t *binding, double now);

typedef enum steam_coop_lobby_event_type {
    /* Host: the lobby exists, its card is written and friends' "Join Game" lands in it: the
       invite dialog (steam_lobby_invite_dialog) works now. */
    STEAM_COOP_LOBBY_EVENT_HOSTING = 1,
    /* Host: no lobby now (reason, coop_lobby_end_name): never made, closed by the host's leave,
       or dropped by Steam. The run and its seated guests go on; steam_coop_lobby_host makes a new
       lobby when the game wants one. */
    STEAM_COOP_LOBBY_EVENT_LOBBY_LOST,
    /* Guest: open a guest link (steam_coop_lobby_open_guest_link) and a session on it. A DIAL
       after a reported close is a redial inside the admission grace: the game destroyed the
       refused link and session when it reported the close. */
    STEAM_COOP_LOBBY_EVENT_DIAL,
    /* Guest: seated in the host's session. */
    STEAM_COOP_LOBBY_EVENT_IN_ROOM,
    /* Guest: the join or the run is over (reason, coop_lobby_end_name). The game closes the link
       and session if it still has them. */
    STEAM_COOP_LOBBY_EVENT_ENDED,
    /* Steam asks to join `lobby`: an invite accepted or a friend's "Join Game". Never followed by
       itself: outside a run the game calls steam_coop_lobby_join; in one it asks the player. */
    STEAM_COOP_LOBBY_EVENT_JOIN_REQUESTED,
} steam_coop_lobby_event_type_t;

typedef struct steam_coop_lobby_event {
    steam_coop_lobby_event_type_t type;
    uint64_t lobby;
    uint32_t reason; /* LOBBY_LOST, ENDED */
} steam_coop_lobby_event_t;

/* The next event; false (and `out` zeroed) when none waits. At most 32 wait; the oldest goes. */
bool steam_coop_lobby_next_event(steam_coop_lobby_t *binding, steam_coop_lobby_event_t *out);

/* Host: the link guests reach, P2P on virtual_port or IP on 127.0.0.1:dial_local_port, with
   steam_coop_lobby_admit as its admission whatever `config` says. Any time, with or without a
   lobby: a solo run may open its room later. NULL as the steam_net_link open is. */
net_link_t *steam_coop_lobby_open_host_link(steam_coop_lobby_t *binding, const steam_net_link_config_t *config);
/* Guest, once per DIAL: the link to the lobby's owner over P2P, or to 127.0.0.1 under
   dial_local_port when the owner is this account. NULL outside a DIAL waiting for its link;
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
