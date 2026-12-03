#ifndef FEATURES_COOP_NET_COOP_LOBBY_H
#define FEATURES_COOP_NET_COOP_LOBBY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The way into a session through a lobby service (a Steam lobby, a room server): the card a host
   publishes so a guest refuses another build before it dials, who the host admits, and the
   flow both sides walk. No lobby service and no transport is named here: the caller does every
   lobby call and every dial, feeds what comes back, and gets the next action.

   Lobby data, member lists and join requests are untrusted. A card that does not parse ends the
   flow with COOP_CLOSE_FORMAT; nothing here asserts on what a peer or the service wrote. The
   card only spares a doomed dial: the session's handshake checks the same keys and decides. */

enum {
    /* Buffer for a card, terminator included. A card is at most 29 characters; anything longer
       is not a card. */
    COOP_LOBBY_CARD_MAX = 32,
};
#define COOP_LOBBY_CARD_KEY "coop"

/* Writes the host's card, `p<COOP_SESSION_PROTOCOL>.b<build_key as 16 lowercase hex>`, into
   `out`. Returns its length, or 0 when `size` is below COOP_LOBBY_CARD_MAX. */
size_t coop_lobby_card_write(char *out, size_t size, uint64_t build_key);

/* What a guest with `build_key` would be refused with by that host, read from the card text the
   lobby holds: 0 (dial), COOP_CLOSE_VERSION, COOP_CLOSE_BUILD or COOP_CLOSE_FORMAT (no card,
   an empty one, or one that does not parse). The protocol is read first and alone, so a card
   of a later protocol whose rest this build cannot read still reads VERSION. Reads at most
   COOP_LOBBY_CARD_MAX bytes of `text`. */
uint32_t coop_lobby_card_check(const char *text, uint64_t build_key);

/* Who the host admits: a member of its lobby now, or anyone admitted earlier in this run, whose
   seat is held until the run ends even after it leaves the lobby. */
enum { COOP_LOBBY_ADMITTED_MAX = 32 };
typedef struct coop_lobby_admitted {
    uint64_t ids[COOP_LOBBY_ADMITTED_MAX];
    uint32_t count;
} coop_lobby_admitted_t;

/* 0 to admit `id`, remembered for the rest of the run; COOP_CLOSE_NOT_INVITED to refuse it.
   Identity 0 is always refused. `members` is the lobby's member list as the caller read it
   (NULL with count 0: the lobby is gone, only earlier admissions remain). A member admitted
   while the list of earlier admissions is full is admitted and not remembered. */
uint32_t coop_lobby_admit(coop_lobby_admitted_t *admitted, uint64_t id, const uint64_t *members, uint32_t member_count);
/* At a run's end: every held seat is free again. */
void coop_lobby_admitted_clear(coop_lobby_admitted_t *admitted);

/* The flow. Ends that belong to the lobby, not the session, take numbers no link or session
   reason uses; any other end is the session's or link's reason as it came (coop_close_name). */
enum {
    COOP_LOBBY_END_CREATE_FAILED = 3001, /* the service made no lobby (offline, refused, too many) */
    COOP_LOBBY_END_FULL = 3002,          /* the lobby has no room */
    COOP_LOBBY_END_GONE = 3003,          /* the lobby no longer exists */
    COOP_LOBBY_END_DENIED = 3004,        /* the service will not let this player in (banned, blocked, limited) */
    COOP_LOBBY_END_ENTER_FAILED = 3005,  /* the service failed to enter it for a reason of its own */
    COOP_LOBBY_END_NO_CARD = 3006,       /* the host published no card in time */
    COOP_LOBBY_END_TIMEOUT = 3007,       /* the service did not answer a create or an enter in time */
    COOP_LOBBY_END_KICKED = 3008,        /* the service removed this player from the lobby (on Steam: a lost connection) */
};
/* A short English name for logs: the lobby ends above, else coop_close_name. */
const char *coop_lobby_end_name(uint32_t reason);

typedef enum coop_lobby_state {
    COOP_LOBBY_IDLE = 0,
    COOP_LOBBY_CREATING, /* host: the service is making the lobby */
    COOP_LOBBY_HOSTING,  /* host: the lobby exists and its card is written; players come and go */
    COOP_LOBBY_ENTERING, /* guest: the service is putting this player in the lobby */
    COOP_LOBBY_CHECKING, /* guest: waiting for the host's card and comparing it */
    COOP_LOBBY_DIALING,  /* guest: the link is connecting to the lobby's owner */
    COOP_LOBBY_SEATING,  /* guest: connected, the session's handshake runs */
    COOP_LOBBY_IN_ROOM,  /* guest: seated in the host's session */
    COOP_LOBBY_ENDED,    /* see coop_lobby_flow_reason */
} coop_lobby_state_t;

/* What the caller does now, once, after the call that returned it. */
typedef enum coop_lobby_action {
    COOP_LOBBY_ACT_NONE = 0,
    COOP_LOBBY_ACT_CREATE,     /* ask the service for a lobby */
    COOP_LOBBY_ACT_WRITE_CARD, /* write coop_lobby_card_write's text under COOP_LOBBY_CARD_KEY */
    COOP_LOBBY_ACT_ENTER,      /* ask the service to enter coop_lobby_flow_lobby */
    COOP_LOBBY_ACT_DIAL,       /* open a guest link to coop_lobby_flow_host_id and a session on it */
    COOP_LOBBY_ACT_LEAVE,      /* close the session, if any, and leave the lobby */
} coop_lobby_action_t;

/* How the service answered an enter, as the caller's binding classifies it. */
typedef enum coop_lobby_entered {
    COOP_LOBBY_ENTERED_OK = 0,
    COOP_LOBBY_ENTERED_FULL,
    COOP_LOBBY_ENTERED_GONE,
    COOP_LOBBY_ENTERED_DENIED,
    COOP_LOBBY_ENTERED_ERROR,
} coop_lobby_entered_t;

typedef struct coop_lobby_flow_config {
    /* Longest wait for the service to create or enter a lobby, seconds. 1..120; zero: 20. */
    float service_timeout_s;
    /* Longest wait after entering for a card to appear, seconds. 0.5..60; zero: 5. */
    float card_timeout_s;
} coop_lobby_flow_config_t;

typedef struct coop_lobby_flow {
    coop_lobby_flow_config_t config;
    coop_lobby_state_t state;
    bool host;
    uint32_t reason;
    uint64_t lobby;
    uint64_t host_id;
    double deadline;
} coop_lobby_flow_t;

/* False when a timeout in `config` is out of range; NULL config: defaults. */
bool coop_lobby_flow_init(coop_lobby_flow_t *flow, const coop_lobby_flow_config_t *config);

/* Starts a flow from IDLE or ENDED; ACT_NONE (and nothing changes) from any other state: a
   join request in the middle of a run is the caller's to show, not to follow. A join takes the
   lobby id as the binding validated it; 0 is refused. */
coop_lobby_action_t coop_lobby_flow_host(coop_lobby_flow_t *flow, double now);
coop_lobby_action_t coop_lobby_flow_join(coop_lobby_flow_t *flow, uint64_t lobby, double now);

/* The service's answers. Each is ignored outside the state that waits for it. */
coop_lobby_action_t coop_lobby_flow_created(coop_lobby_flow_t *flow, bool ok, uint64_t lobby);
/* `owner` is the lobby's owner as read right after entering; 0 ends with GONE. */
coop_lobby_action_t coop_lobby_flow_entered(coop_lobby_flow_t *flow, coop_lobby_entered_t answer, uint64_t owner, double now);
/* The card text as the lobby holds it now; NULL or "" while the host has written none. */
coop_lobby_action_t coop_lobby_flow_card(coop_lobby_flow_t *flow, const char *text, uint64_t build_key);
/* The owner as read now, after any lobby change; 0 when the lobby has none. A guest whose host
   is no longer the owner ends with COOP_CLOSE_HOST_LEFT: there is no host migration. */
coop_lobby_action_t coop_lobby_flow_owner(coop_lobby_flow_t *flow, uint64_t owner);
/* A member left or dropped. A guest whose host left ends with COOP_CLOSE_HOST_LEFT; a host
   ignores it, as the seat is held. */
coop_lobby_action_t coop_lobby_flow_member_left(coop_lobby_flow_t *flow, uint64_t member);
coop_lobby_action_t coop_lobby_flow_kicked(coop_lobby_flow_t *flow);

/* The link and session, guest side. */
coop_lobby_action_t coop_lobby_flow_connected(coop_lobby_flow_t *flow);
coop_lobby_action_t coop_lobby_flow_seated(coop_lobby_flow_t *flow);
/* The link or session ended with `reason` (a net-link reason or a coop close code). */
coop_lobby_action_t coop_lobby_flow_closed(coop_lobby_flow_t *flow, uint32_t reason);

/* This player stops: a guest leaves, a host ends its run. ENDED with COOP_CLOSE_LEFT (guest)
   or COOP_CLOSE_HOST_LEFT (host). */
coop_lobby_action_t coop_lobby_flow_leave(coop_lobby_flow_t *flow);
/* Deadlines: the service's answer, the card. */
coop_lobby_action_t coop_lobby_flow_update(coop_lobby_flow_t *flow, double now);

coop_lobby_state_t coop_lobby_flow_state(const coop_lobby_flow_t *flow);
uint32_t coop_lobby_flow_reason(const coop_lobby_flow_t *flow); /* 0 until ENDED */
uint64_t coop_lobby_flow_lobby(const coop_lobby_flow_t *flow);
uint64_t coop_lobby_flow_host_id(const coop_lobby_flow_t *flow); /* guest: the owner it dials */
bool coop_lobby_flow_is_host(const coop_lobby_flow_t *flow);
const char *coop_lobby_state_name(coop_lobby_state_t state);

#ifdef __cplusplus
}
#endif

#endif
