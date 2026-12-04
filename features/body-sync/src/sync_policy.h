#ifndef BODY_SYNC_SYNC_POLICY_H
#define BODY_SYNC_SYNC_POLICY_H

/* The authority policy: every handover the caller does not ask for. Pure C, no Box3D: the shell
   gathers a body's contacts and motion, sync_authority asks these calls and moves the body as they
   say. The host owns every free body. A body a guest threw or dropped (a hold until settled) goes
   back to the host at its first touch of a body that is not static, when it sleeps, or after
   SYNC_POLICY_AGE_TICKS of flight. */

#include <stdbool.h>
#include <stdint.h>

/* A sleeping body still within these of the pose it fell asleep at rests. */
#define SYNC_POLICY_QUIET_M 0.002f
#define SYNC_POLICY_QUIET_RAD 0.004f
/* No throw owns a body for ever: ticks of flight before it goes back. */
#define SYNC_POLICY_AGE_TICKS 600u
/* A thrown or dropped body's flight (a hold until settled), after a step: true when it goes back
   to the host (on the host: the hold ends). One that never sleeps and meets nothing but static
   bodies (rolling on a floor) goes back after SYNC_POLICY_AGE_TICKS of flight. */
typedef struct sync_policy_flight_in {
    bool asleep;
    bool touched_body; /* began touching a body that is neither static nor its last holder */
    uint32_t age;      /* ticks in a row this side has flown it */
} sync_policy_flight_in_t;
bool sync_policy_flight_returns(const sync_policy_flight_in_t *in);

/* The longest a contact report may trail the ownership it names, seconds: past an ownership's end
   the host still takes its owner's reports for a round trip, a playback delay and a tick (what was
   in flight before she heard), capped here. Above the slowest honest path (a 300 ms round trip, the
   0.1 s delay and a tick: 0.42 s). */
#define SYNC_POLICY_GRACE_MAX_S 1.0f
/* Ticks of that grace: a round trip, a playback delay and a tick, at most SYNC_POLICY_GRACE_MAX_S. */
float sync_policy_grace_ticks(float round_trip_ticks, float delay_ticks, uint32_t tick_hz);
/* Ticks the host keeps a slot it unbound from a generation equal modulo 16 to the one it held
   (sync_authority_bind): the grace cap and the longest playback delay. A record the old owner
   sent before it heard of the unbind arrives within that on a path whose round trip is inside the
   cap, so the real seam's 4 generation bits never read it as the new body's. */
uint32_t sync_policy_rebind_ticks(uint32_t tick_hz);

#endif
