#ifndef BODY_SYNC_SYNC_POLICY_H
#define BODY_SYNC_SYNC_POLICY_H

/* The authority policy: every handover the caller does not ask for. Pure C, no Box3D: the shell
   gathers a body's contacts and motion, sync_authority asks these calls and moves the body as they
   say. The host owns every free body. A body a guest threw, dropped or took by touch (a hold until
   settled) goes back to the host at its first touch of a body that is neither static nor one its
   owner simulates, when it sleeps, or after SYNC_POLICY_AGE_TICKS of flight. */

#include <stdbool.h>
#include <stdint.h>

/* A sleeping body still within these of the pose it fell asleep at rests. */
#define SYNC_POLICY_QUIET_M 0.002f
#define SYNC_POLICY_QUIET_RAD 0.004f
/* No throw owns a body for ever: ticks of flight before it goes back. */
#define SYNC_POLICY_AGE_TICKS 600u
/* A guest's body takes the touchable copies it is about to meet (body_sync_claim_touched) only from
   this speed (m/s) or spin (rad/s): a walk or a throw, not a settling pile, which would take back
   each neighbour that went back to the host at rest a moment before it. */
#define SYNC_POLICY_TOUCH_SPEED 0.5f
#define SYNC_POLICY_TOUCH_SPIN 2.0f
/* A body slower than both (m/s, rad/s) is still; a flight still for SYNC_POLICY_STILL_S rests,
   asleep or not (a pile leaning on a character that never sleeps keeps its island awake). */
#define SYNC_POLICY_STILL_SPEED 0.05f
#define SYNC_POLICY_STILL_SPIN 0.1f
#define SYNC_POLICY_STILL_S 0.5f
/* A thrown or dropped body's flight (a hold until settled), after a step: true when it goes back
   to the host (on the host: the hold ends). One that never sleeps and meets nothing but static
   bodies (rolling on a floor) goes back after SYNC_POLICY_AGE_TICKS of flight. */
typedef struct sync_policy_flight_in {
    bool asleep; /* or still for SYNC_POLICY_STILL_S */
    bool touched_body; /* began touching a body that is neither static, its last holder, nor simulated by its owner */
    uint32_t age;      /* ticks in a row this side has flown it */
} sync_policy_flight_in_t;
bool sync_policy_flight_returns(const sync_policy_flight_in_t *in);

/* How long past an ownership's end the host takes its owner's contact reports, seconds: what she
   sent before she heard of the end, on a reliable lane that may resend it twice at a 300 ms round
   trip. A guest stops reporting once she yields, so only honest late reports gain from it. */
#define SYNC_POLICY_GRACE_S 1.0f
/* Ticks the host keeps a slot it unbound from a generation equal modulo 16 to the one it held
   (sync_authority_bind): the grace and the longest playback delay. A record the old owner
   sent before it heard of the unbind arrives within that on a path whose round trip is inside the
   grace, so the real seam's 4 generation bits never read it as the new body's. */
uint32_t sync_policy_rebind_ticks(uint32_t tick_hz);

#endif
