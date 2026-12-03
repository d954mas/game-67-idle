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
/* A take's evidence on the host: one of the claimant's agents within reach of the body, judged
   when the claim arrives, before that tick's apply. The claim and the contact's state cross the
   same one-way trip, so the agent's copy trails the contact by a playback delay and a tick; a
   claim the record lane resends arrives a round trip and more late, the copy then that much less
   the delay ahead of the contact. The body the guest touched was its copy of the host's body, a
   one-way trip and a playback delay old, and the claim takes the way back: the host's body is a
   round trip, a delay and a tick on. Both stay within a round trip, a playback delay and a tick
   of travel (sync_policy_take_reach; the guest's delay taken as the host's own). The slop
   is what that leaves: a contact starts at Box3D's 2 cm speculative distance, a pose rounds to
   the copy grid (a 3.4 mm cell diagonal) and its turn by up to 0.0195 rad (1 cm at the corner of
   a 0.5 m body), 0.035 m in all. Over the stand's authority and layer scenes at 100-300 ms no
   granted take's gap passed its travel, and the nearest refusal passed it by 0.26 m: 0.15 m is
   four times the derived bound and stays inside that empty band. */
#define SYNC_POLICY_TAKE_SLOP_M 0.15f

/* A thrown or dropped body's flight (a hold until settled), after a step: true when it goes back
   to the host (on the host: the hold ends). One that never sleeps and meets nothing but static
   bodies (rolling on a floor) goes back after SYNC_POLICY_AGE_TICKS of flight. */
typedef struct sync_policy_flight_in {
    bool asleep;
    bool touched_body; /* began touching a body that is neither static nor its last holder */
    uint32_t age;      /* ticks in a row this side has flown it */
} sync_policy_flight_in_t;
bool sync_policy_flight_returns(const sync_policy_flight_in_t *in);

/* The longest the host's evidence may trail a guest, seconds. A guest that acknowledges late
   raises its measured round trip, and with it a take's and a contact's reach and a contact
   claim's grace: past this neither grows. Above the stand's slowest honest path (a 300 ms round
   trip, the default longest delay of 15 ticks at 60 Hz and a tick: 0.57 s). */
#define SYNC_POLICY_EVIDENCE_AGE_MAX_S 1.0f
/* Ticks the host's copy of a guest's agent trails that guest: a round trip, a playback delay
   and a tick, at most SYNC_POLICY_EVIDENCE_AGE_MAX_S. */
float sync_policy_evidence_ticks(float round_trip_ticks, float delay_ticks, uint32_t tick_hz);
/* Ticks the host keeps a slot it unbound from a generation equal modulo 16 to the one it held
   (sync_authority_bind): the evidence cap and the longest playback delay. A record the old owner
   sent before it heard of the unbind arrives within that on a path whose round trip is inside the
   cap, so the real seam's 4 generation bits never read it as the new body's. */
uint32_t sync_policy_rebind_ticks(uint32_t tick_hz);
/* The sender ticks between two states the host keeps of an agent past its ring (`poses` of them):
   enough to span SYNC_POLICY_EVIDENCE_AGE_MAX_S and a chord's spacing, at least one. Each kept
   state extends along its own step for at most SYNC_POLICY_CHORD_TICKS_MAX ticks, so up to that
   stride (252 Hz with 64 states) every contact tick lies on from one of them; a higher rate leaves
   gaps, contacts missed, never forged. */
uint32_t sync_policy_agent_stride(uint32_t tick_hz, uint32_t poses);
/* How far a body's own path may bend from its straight line before its contact, m/s^2: gravity
   (the stand's 12) with room for a game's stronger one and drag. It applies only where the host
   saw the path: over a short chord (4 ticks: 4.4 cm) and over the slack after the last state (a
   playback delay and a tick: 0.14 m at 7 ticks). */
#define SYNC_POLICY_CONTACT_BEND_MS2 20.0f
/* The longest spacing, ticks, of two taken states whose chord still shows the path between them.
   A longer one is a gap in the host's evidence: its two states count only as points, never as a
   path grown over the gap. At 25 % loss three states lost in a row come once in 64; an awake body
   slower than SYNC_FAST_SPEED goes out every 1-4 ticks and moves at most 3.4 cm between two of its
   states (sync_sender.h), inside the slop of its points. */
#define SYNC_POLICY_CHORD_TICKS_MAX 4u
/* How late a contact claim or a take may reach the host after a state it rests on, in the
   claim's graces (a round trip, a playback delay and a tick; at most
   SYNC_POLICY_EVIDENCE_AGE_MAX_S): one for its own trip, one for the record lane resending it.
   The host's own ticks measure it, never the claim's stamp. Over the claims sweep the latest
   honest claim came 1.33 graces after its state (two resends at 25 % loss); a take 8 ticks. */
#define SYNC_POLICY_CLAIM_LAG_GRACES 2u
/* The longest a guest's claim may wait for the host's answer, seconds: the claim reaches the host
   within SYNC_POLICY_CLAIM_LAG_GRACES graces (its trip and one resend of the record lane), the host
   answers in the tick it polls it, and the answer comes back within one more grace (a grace holds
   a round trip, a playback delay and a tick); each grace is at most SYNC_POLICY_EVIDENCE_AGE_MAX_S.
   3 s, 180 ticks at 60 Hz. Past it the claimant releases the body as refused, so a lost or withheld
   answer never leaves a grab hanging; a longer outage refuses the grab instead of granting it. */
#define SYNC_POLICY_CLAIM_ANSWER_MAX_S ((float)(SYNC_POLICY_CLAIM_LAG_GRACES + 1u) * SYNC_POLICY_EVIDENCE_AGE_MAX_S)
/* The distance between two axis-aligned boxes given by their low and high corners, 0 where
   they overlap: the evidence's gap. INFINITY for a corner that is not finite, so a broken pose
   never reads as touching. */
float sync_policy_box_gap(const float lo[3], const float hi[3], const float other_lo[3], const float other_hi[3]);

#endif
