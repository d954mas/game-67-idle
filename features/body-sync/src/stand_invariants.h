#ifndef BODY_SYNC_STAND_INVARIANTS_H
#define BODY_SYNC_STAND_INVARIANTS_H

/* The six invariants every stand run asserts (README "Invariants"):
     1 finite        no pose any endpoint reads is NaN or infinite;
     2 one_owner     after settling, exactly one endpoint simulates each body and every endpoint
                     names the same seat;
     3 at_rest       at rest, each copy lies within STAND_INV_REST_M and STAND_INV_REST_DEG of its
                     owner's pose;
     4 not_frozen    a body that moves at its owner is never frozen on any other endpoint's copy,
                     the host's included, for STAND_INV_FROZEN_TICKS in a row, at any tick;
     5 rare          a copy's rare block (owner seat, hold, holder, base type, motion locks, flags,
                     data) agrees with the host's within 2 s plus the path's round trip;
     6 effects_once  no effect is applied twice, and none that was due is missing.
   Pure C, no Box3D: the runner reads its worlds and hands each checker facts, so a synthetic
   trace tests a checker alone. A checker keeps its first offence's text and counts the rest. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STAND_INV_REST_M 0.01f
#define STAND_INV_REST_DEG 2.0f
/* A copy whose drawn pose moved less than STILL_M in a tick while its owner moved more than
   MOVING_M is still; 2 s of that in a row is frozen. The 2 s cover the playback delay, a hitch
   and the copy's wait for a clear placement; a path cut, stalled or deaf excuses the copy. */
#define STAND_INV_STILL_M 1e-5f
#define STAND_INV_MOVING_M 1e-3f
#define STAND_INV_FROZEN_TICKS 120u
#define STAND_INV_RARE_TICKS 120u

enum { STAND_INV_ENDPOINTS = 4, STAND_INV_BODIES = 1024, STAND_INV_TEXT = 160 };

typedef enum stand_inv_kind {
    STAND_INV_FINITE = 0,
    STAND_INV_ONE_OWNER,
    STAND_INV_AT_REST,
    STAND_INV_NOT_FROZEN,
    STAND_INV_RARE,
    STAND_INV_EFFECTS_ONCE,
    STAND_INV_COUNT,
} stand_inv_kind_t;

typedef struct stand_inv_verdict {
    uint32_t offences;
    double worst; /* the largest measure an offence or a pass read, in the checker's unit */
    char first[STAND_INV_TEXT];
} stand_inv_verdict_t;

typedef struct stand_inv {
    stand_inv_verdict_t verdict[STAND_INV_COUNT];
    uint32_t still[STAND_INV_ENDPOINTS][STAND_INV_BODIES];    /* not_frozen: still ticks in a row */
    uint32_t disagree[STAND_INV_ENDPOINTS][STAND_INV_BODIES]; /* rare: disagreeing ticks in a row */
} stand_inv_t;

void stand_inv_init(stand_inv_t *inv);
bool stand_inv_passed(const stand_inv_t *inv, stand_inv_kind_t kind);
const char *stand_inv_name(stand_inv_kind_t kind);
/* Clears one verdict, for a checker judged again at each evaluation. */
void stand_inv_reset(stand_inv_t *inv, stand_inv_kind_t kind);
/* An offence the runner judged itself, against the invariant it breaks. */
void stand_inv_offend(stand_inv_t *inv, stand_inv_kind_t kind, const char *text);

void stand_inv_finite(stand_inv_t *inv, uint32_t tick, uint32_t endpoint, uint32_t slot, const float position[3], const float rotation[4]);
/* `local`: a bit per endpoint in the run that simulates the body; `names_agree`: every endpoint in
   the run names the same owner seat. */
void stand_inv_one_owner(stand_inv_t *inv, uint32_t slot, uint32_t local, bool names_agree);
void stand_inv_at_rest(stand_inv_t *inv, uint32_t endpoint, uint32_t slot, const float owner_position[3], const float owner_rotation[4],
                       const float copy_position[3], const float copy_rotation[4]);
/* One tick of a copy: how far its owner and the copy's drawn pose moved since the last tick.
   `excused`: its path is cut, stalled or deaf, or the copy is no copy now; the count starts over. */
void stand_inv_frozen_tick(stand_inv_t *inv, uint32_t tick, uint32_t endpoint, uint32_t slot, float owner_moved_m, float copy_moved_m,
                           bool excused);
/* One endpoint's view of one body for a tick of not_frozen. */
typedef struct stand_inv_view {
    bool present;        /* the endpoint has the body now */
    bool local;          /* it simulates the body */
    bool impaired;       /* its path is cut, stalled, deaf or joining */
    float sim_moved_m;   /* its own physics pose's move this tick */
    float drawn_moved_m; /* its drawn pose's move this tick */
} stand_inv_view_t;

/* One tick of a body on every endpoint (`views[e]` for endpoint e): the endpoint that simulates it
   is the reference, and every other endpoint that has it is a copy judged by frozen_tick against
   the owner's own move. No single owner (a handover in flight) judges nobody this tick. */
void stand_inv_motion_tick(stand_inv_t *inv, uint32_t tick, uint32_t slot, const stand_inv_view_t *views, uint32_t count);

/* The rare block a copy plays, every field that lasts until its owner changes it. `locks_known`:
   the copy shows its owner's locks (a dynamic copy; a kinematic one is unlocked on purpose). */
typedef struct stand_inv_rare {
    bool bound;
    uint8_t seat;
    uint8_t hold;
    uint32_t holder;
    bool base_kinematic;
    uint8_t flags;
    uint8_t data_size;
    uint8_t data[8];
    bool locks_known;
    uint8_t locks;
} stand_inv_rare_t;

/* Whether a copy's rare block agrees with the host's: unbound on both agrees. */
bool stand_inv_rare_same(const stand_inv_rare_t *host, const stand_inv_rare_t *copy);

/* One tick of a copy's rare block against the host's: `window_ticks` is STAND_INV_RARE_TICKS plus
   the path's round trip. `excused` as for frozen_tick. */
void stand_inv_rare_tick(stand_inv_t *inv, uint32_t tick, uint32_t endpoint, uint32_t slot, bool agrees, bool excused, uint32_t window_ticks);
/* An effect `what` was due `due` times (0 or 1) on an endpoint and applied `applied` times. */
void stand_inv_effect(stand_inv_t *inv, const char *what, uint32_t due, uint32_t applied);

#endif
