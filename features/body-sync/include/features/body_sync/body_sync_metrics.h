#ifndef FEATURES_BODY_SYNC_BODY_SYNC_METRICS_H
#define FEATURES_BODY_SYNC_BODY_SYNC_METRICS_H

#include <stdbool.h>
#include <stdint.h>

#include "features/body_sync/body_sync_scenario.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a stand run measured, as a struct for tests and as JSON (schema "body_sync.metrics.v2",
   written by body_sync_stand_write_json). The JSON holds nothing that differs between two runs
   of one scenario with one seed on one build: no clock, no path, no address, so two such runs
   give byte-equal files.

   Definitions, all on the stand's fixed tick (headless, a frame is a tick):
   - divergence: for each guest and each body bound in both worlds, the distance between the
     guest's drawn position and the host's physics position at the same tick. It includes the
     copy's latency by design (what that guest sees against the truth), so a moving body shows
     divergence however good the sync is: it is not the sync's error, and it grows with the
     receiver's playback delay by design (a body at speed v shows v times the delay more).
   - the playback measures, for each copy whose owner sends to it directly (the host's bodies
     on a guest, a guest's on the host; a guest's body another guest plays through the host
     runs on the host's clock, not its owner's, and is left out), at the owner tick P the copy shows
     (body_sync_playback):
       lag-aligned divergence  |drawn(t) - owner(P)|, the owner's own position at P: what the
                               sync gets wrong once its latency is taken out
       path error              the distance from drawn(t) to the polyline of the owner's
                               positions over owner ticks [P - 30, P + 30]: a cut corner, free of
                               any time shift
       behind                  the owner's newest tick less P, in ticks: how late a copy
                               plays (a frozen or stuck clock shows here)
       steps                   body-ticks where the drawn move exceeds 1.25 times the owner's
                               move over the same playback interval plus 1 cm; those while the
                               copy's render offset is giving a move back are offset steps,
                               counted apart (a slide by design)
       jump                    the drawn move less the owner's move over that interval, largest;
                               a move past 2 m (the render offset's reach) is a snap, counted
                               apart and not a jump
     Each is attributed to the guest on the path: the copy's endpoint, or the owner when the
     copy is on the host. A check of any of them on a guest with no copy measured fails: no
     sample is no evidence.
   - handover jump: a picture's drawn move over one tick less, as a vector, the move of what it
     plays: for a copy whose owner sends to it directly, the owner's move between the owner ticks
     it showed then and now (the tick its owner changes, the new owner's move over one owner tick
     at the one it shows); for a body the endpoint simulates, or a copy with no owner path to
     play, its own step. A placement the render offset takes moves nothing drawn and is no jump;
     the offset's glide is, tick by tick. return_jump is the largest over a return window: from
     the tick a picture's owner of a body turns from a guest to the host, that tick counted, until
     the delay and a tick after the picture first plays a host-owned state with no render offset
     left (its playback clock closing onto the new timeline at most 1.25 times the owner's rate); host, thrower and other guests each draw their own. A window closed before
     that (the run's end, the body gone or taken again) is unmeasured and fails a check of it.
     switch_jump is the host's at the tick a body it simulated turns into a guest's copy.
   - jerk: for each copy the guest draws, |d(t) - d(t-1)| where d(t) is the drawn position's
     move over tick t: a sudden change of motion. Bodies at rest on both ticks are skipped.
   - own delay: ticks from a player's action on its own endpoint until the host's world shows
     it (host_ticks), until the host's answer shows on the actor's world (echo_ticks), and
     until the last other endpoint shows it (seen_ticks). Zero for what is local already.
     host_ticks and seen_ticks count an action that produced something to see: a walk that
     moved its character, a grab or a hit that sent a claim (or, on the host, took effect), a
     throw or a drop. echo_ticks counts only what the host answers: a guest's grab claim and a
     guest's hit claim, set when the answer shows on the actor. A wait, a walk that started at
     its target, a failed grab and a missed punch are in none of the three. A counted action
     never seen within 10 s reads -1 in the JSON and is unbounded for a metric check, which then
     fails and names its label.
   - bytes per second: payload handed to the session, per direction and kind (the seam's kinds
     and the stand's records), mean over the run and the peak one-second window. The session's
     own header bytes are not in them. link_estimate_bytes_per_s is the mean of the link's own
     smoothed rate estimate (net_link_stats), sampled each tick: it lags and is not a count, so
     it may read below the payload rate.

   Metric names for `expect <metric> <= <value>` (worst guest; unit in brackets):
     divergence.max divergence.p95 divergence.mean [m]   rotation.max [deg]
     jerk.max jerk.p95 [m]                                jerk.frames_over [frames]
     host_ticks.max echo_ticks.max seen_ticks.max [ticks]
     bytes_per_s.to_guest bytes_per_s.to_host [bytes/s, mean, all kinds]
     peak_bytes_per_s.to_guest peak_bytes_per_s.to_host [bytes/s]
     stale_ticks.max [ticks]: the most ticks an awake body went between two state packets
       that carried it, either direction (a budgeted sender's starvation)
     deferred.count [records]: records due that a packet's budget left out, both directions
     lag_divergence.max lag_divergence.p95 path_error.max path_error.p95 jump.max [m]
     return_jump.max switch_jump.max [m]   return_jump.count [windows]: a handover's jump (below);
       a guest with none measured, or with a return window unmeasured, fails a check of the max
     step.count offset_step.count snap.count [body-ticks]   behind_ticks.max behind_ticks.p95 [ticks]
     stall.count [body-ticks]: a copy's playback stood still while its owner moved on from the
       pose it shows (an empty buffer)
     catchup_ticks.max [ticks]: the longest run of consecutive ticks one body this guest draws (or the
       host draws of this guest's) sat more than 1 cm or 2 degrees off its physics by its render offset
     carry_gap.max [m]: the farthest the host shows a body this guest's character carries from
       that character's hold point as the host shows it (a guest with no carry fails a check)
     join_drift.max [m]: the farthest a guest that joined late drew a body the host held at the
       join from its table pose, before the copy played its owner's first state; the worst of the
       guests that measured one (a run where none did fails a check)
     aligned_gap.max aligned_gap.p95 local_correction.max [m]   local_turn.max [deg]
     claims.count claims_overflow.count claims_repeat.count claims_rejected.count claims_idle.count
     claim_effects.count claims_format.count claims_ended.count [claims]
     cues_played.count cues_expected.count cue_echoes.count cue_seen.count cue_refused.count [cues]:
       on this guest's world, the cues (body_sync_cues.h) it played and should have played once
       each (its own, and the host's copies of the accepted ones), its own cues that came back
       from the host (never played again), copies or older cues the window dropped, and cues
       it refused
     cues_heard.count [cues]: the cues made elsewhere this guest played; the metric is the fewest
       any guest heard, so a floor binds every guest
     cue_lead_ticks.max [ticks]: a relayed cue plays when this guest's picture of its origin
       reaches the cue's tick; the most a played cue's tick led that picture (cue tick - picture
       tick: 0 or just under when it waited for it, above 0 when it played early)
     cue_late_ticks.max [ticks]: the most a relayed cue trailed its picture, one that came after
       the picture had passed its tick (the record lane resending a lost packet), on this guest's
       world or, for this guest's cues, on the host's
     cue_early.count [cues]: relayed cues played before their picture (the hold full, or 30 ticks
       waited), on this guest's world or, for her cues, on the host's; cue_shed.count: the host's
       cue records to this guest a full queue shed, still owed (cues_once fails on them)
     claim_timeouts.count [claims]: this guest's claims the host left unanswered past 3 s, released
       as refused
     cue_capped.count [claims]: this guest's claims that came past the host's cue cap in one host
       tick: judged as intents without a cue, the cue neither played nor relayed
     send_rate.min [ticks a second]: the fewest ticks of a whole second in which the host's session
       took a state packet to this guest, over the seconds one was due (a second whose every try
       was refused reads 0): below the tick rate once the host's pacing (coop_pace) slowed for a
       weak channel. A check over several guests reads the slowest
     send_tries.min [ticks a second]: the same over the ticks in which the host tried one, taken or
       not: the host's own pacing, which a session refusing an unpaced host's surplus hides from
       send_rate
     send_shortfall.end [ticks]: the tick rate less the ticks of the run's last whole second that
       carried a state packet to this guest: near 0 once the pace came back
     cue_implausible.count [cues]: relayed cues this guest refused, and this guest's claims the
       host refused, for a tick further from the receiver's picture of the cue's origin than
       BODY_SYNC_CUE_FAR_TICKS (body_sync_cues.h); cues_once fails on any
     own_ticks.max [actor ticks]: the worst own action's ticks from its input until its actor's
       own picture shows it: a walk's character or a thrown body drawn moving with the action's
       own step rather than the motion before it, a grabbed body carried in the actor's hand,
       a punch's swing in the actor's activity. A walk done unmoved is not measured; one never
       shown (a walk that failed unmoved included), or no own action at all, fails a check
     late_drops.count [records]: for each recall or removal (the scenario's p0 recall and remove)
       of a body the guest simulated, the guest's states and records of that body the host's seam
       dropped as speaking for her ended ownership (body_sync_old_owner_drops: her old number, or
       the id unbound) from the host's move until she stopped simulating the body, and the run's
       slowest one-way trip and longest cut, stall or deafness after: the old owner's late
       packets. Older samples and other bodies never count; a window still open counts so far
   - claims: a guest's hit and impact claims the host parsed. Each lands in exactly one of
     overflow (its seat's queue for the tick was full), repeat (an impact key judged before),
     rejected (the seam's gate said STALE or REVOKED, or the stand's limits or rules refused it:
     a gap past the reach, a claimed speed past the approach the host saw, a hit out of range),
     idle (accepted, nothing left to do: a target already broken or felled) and effects.
     claims_format counts the guest's stand records the parser refused (dropped). claims_ended
     counts the claims the seam's gate passed after the agent's ownership ended, within its grace.
   - lag-aligned gap: two pictures of one moment, while the body moves. A copy an endpoint plays
     (a guest the host's bodies, the host a guest's) against what its owner drew at the owner tick
     the copy shows. It takes the latency out of divergence. A third seat's body plays on the
     host's clock and is left out.
   - local correction: what the seam moved a body a guest simulates (its character excepted)
     beyond its own step, its move at the apply plus the change of its render offset: the
     thrower's own corrections; local_turn the same of its rotation, the offset's turn after the
     seam's turn at the apply.
   - flush_over_limit: ticks where one path's state packet and that tick's seam records
     together pass the session's largest state payload: a transport that packs one flush into
     one datagram would split them there. */

#define BODY_SYNC_METRICS_SCHEMA "body_sync.metrics.v2"
/* A drawn move that changes by more than this between two ticks counts in jerk.frames_over. */
#define BODY_SYNC_JERK_OVER_M 0.05f

/* The stand's own record kinds, counted beside the seam's (body_sync_traffic_kind_t). */
typedef enum body_sync_stand_kind {
    BODY_SYNC_STAND_KIND_CLAIM = 0, /* hit and impact claims from a guest */
    BODY_SYNC_STAND_KIND_VERDICT,   /* the host's answers: refusal, knockdown, rejected hit */
    BODY_SYNC_STAND_KIND_SPAWN,
    BODY_SYNC_STAND_KIND_REMOVE,
    BODY_SYNC_STAND_KIND_CUE, /* the host's copies of cues (body_sync_cues.h) */
    BODY_SYNC_STAND_KIND_COUNT,
} body_sync_stand_kind_t;
/* "claim", "verdict", "spawn", "remove"; "unknown" past the last. */
const char *body_sync_stand_kind_name(body_sync_stand_kind_t kind);

/* Seam kinds first, then the stand's: the JSON's per-kind keys in this order. The seam's count
   is repeated here to keep this header free of Box3D; the stand asserts it statically against
   BODY_SYNC_TRAFFIC_COUNT. */
enum {
    BODY_SYNC_SEAM_KINDS = 5,
    BODY_SYNC_KINDS_ALL = BODY_SYNC_SEAM_KINDS + BODY_SYNC_STAND_KIND_COUNT,
};

typedef struct body_sync_bytes {
    double mean_bytes_per_s[BODY_SYNC_KINDS_ALL];
    double peak_bytes_per_s[BODY_SYNC_KINDS_ALL];
    uint64_t total_bytes[BODY_SYNC_KINDS_ALL];
    double link_estimate_bytes_per_s; /* the link's own lagging estimate, not a count; -1 unknown */
} body_sync_bytes_t;

typedef struct body_sync_guest_metrics {
    uint8_t seat;
    double divergence_max_m, divergence_p95_m, divergence_mean_m;
    double rotation_max_deg;
    double jerk_max_m, jerk_p95_m;
    uint32_t jerk_frames_over;
    double lag_divergence_max_m, lag_divergence_p95_m;
    double path_error_max_m, path_error_p95_m;
    uint32_t step_count, offset_step_count, snap_count, stall_count;
    double jump_max_m;
    /* return_jump: per return of a body to the host, the largest per-tick jump of each picture of it
       over the return window; host: the host's picture of this guest's returns, own: this guest's
       of its own, other: this guest's of other guests' returns; max: the largest of the three,
       count: the windows measured. switch_jump: the host's picture at the tick a body it simulated
       turns into this guest's copy (a grab). */
    double return_jump_max_m, return_jump_host_m, return_jump_own_m, return_jump_other_m;
    uint32_t return_jumps;
    uint32_t return_unsettled; /* windows closed before their picture played the host: a check of return_jump fails */
    double switch_jump_max_m;
    uint32_t switch_jumps;
    /* The lag-aligned gap: each picture of a moving body against its owner's own picture at the
       owner tick it shows (README "Metrics"); local_correction: what the seam moved a body this
       guest simulates beyond its own step (the thrower's corrections), an offset left from its
       time as a copy decaying uncounted. */
    double aligned_gap_max_m, aligned_gap_p95_m;
    uint32_t aligned_samples;
    double local_correction_max_m;
    double local_turn_max_deg; /* its turn: the same correction of the body's rotation */
    uint32_t local_samples;    /* body-ticks those two measured: none, for a guest that threw, fails a check of them */
    /* Its takes that lost while their claim waited, and the farthest drawn pose handed back to the
       winner's (body_sync_lost_take); the glide off it is left out of the lag-aligned gap. */
    uint32_t lost_takes;
    double lost_take_max_m;
    double behind_max_ticks, behind_p95_ticks;
    uint64_t playback_samples; /* copy-ticks the playback measures saw */
    /* "carry": the farthest the host showed a body this guest's character carries from that
       character's hold point, over the ticks it showed one (carry_ticks). */
    double carry_gap_max_m;
    uint32_t carry_ticks;
    /* "join": a late joiner's copies of the bodies the host held at the join, from the table pose
       until each played its owner's first state, over the copy-ticks measured (join_ticks). */
    double join_drift_max_m;
    uint32_t join_ticks;
    uint32_t catchup_max_ticks;  /* the longest run of ticks one body was drawn off its physics by its render offset */
    body_sync_bytes_t to_guest; /* the host's sends to this seat */
    body_sync_bytes_t to_host;  /* this seat's sends to the host */
    double rtt_ms, loss;        /* the session's last estimate on the host, negative unknown */
    uint32_t refused, stale, rejected; /* the seam's counts on both ends of this path */
    /* What the host's seam dropped of this seat's bytes of a body it simulated, as its ended
       ownership's, from each recall or removal of the body until it stopped and one slowest trip
       more: its late packets. */
    uint32_t late_drops;
    uint64_t deferred;                 /* both ends: due records the budget left out */
    uint32_t stale_max_ticks;          /* the worse end */
    uint32_t flush_over_limit;         /* ticks, both directions */
    uint32_t packets_to_guest;         /* state packets the host's seam wrote to this seat */
    uint64_t records_to_guest;         /* body records in them */
    /* This seat's claims on the host (see "claims" above): claims = overflow + repeat + rejected
       + idle + effects. */
    uint32_t claims, claims_overflow, claims_repeat, claims_rejected, claims_idle, claim_effects, claims_format;
    /* Of the claims the seam's gate let through, those it judged after the agent's ownership had
       ended (the release before the claim of a flight a heavy body ends). */
    uint32_t claims_ended;
    /* Cues on this guest's world (see "cues" above). */
    uint32_t cues_played, cues_expected, cue_echoes, cue_seen, cue_refused;
    uint32_t cues_heard, cue_early, cue_shed;
    double cue_lead_ticks_max, cue_late_ticks_max;
    uint32_t claim_timeouts; /* this guest's claims the host left unanswered past the limit */
    uint32_t cue_capped;     /* this guest's claims whose cue the host's per-tick cap dropped */
    uint32_t cue_implausible; /* cues refused as stamped far from their origin's picture (FAR) */
    /* Ticks a second the host sent this guest a state packet: the lowest over the whole seconds
       it sent any, and how far the last whole second fell short of every tick. */
    uint32_t send_rate_min;
    uint32_t send_tries_min;
    uint32_t send_shortfall_end;
    uint32_t state_flooded; /* this guest's state packets the host's session dropped past its cap */
} body_sync_guest_metrics_t;

typedef struct body_sync_action_metrics {
    uint32_t line;
    char label[BODY_SYNC_LABEL_MAX];
    uint8_t player;
    body_sync_verb_t verb;
    uint32_t start_tick;          /* UINT32_MAX when it never started */
    body_sync_outcome_t outcome;
    int32_t host_ticks, echo_ticks, seen_ticks; /* -1: never seen */
    bool own;          /* a walk, grab, punch or throw measured on its actor's own picture */
    int32_t own_ticks; /* actor ticks from its input until that picture shows it; -1 never or not measured */
    bool shows;    /* counts for host_ticks and seen_ticks */
    bool answered; /* counts for echo_ticks */
} body_sync_action_metrics_t;

typedef struct body_sync_check_metrics {
    uint32_t line;
    body_sync_expect_kind_t kind;
    bool passed;
    double value; /* what was measured, in the check's unit; for counts, the count */
    double limit;
    char detail[BODY_SYNC_ERROR_TEXT_MAX]; /* the first offender when it failed: body, tick, endpoint */
} body_sync_check_metrics_t;

typedef struct body_sync_report {
    char scenario[BODY_SYNC_NAME_MAX];
    char scene[BODY_SYNC_NAME_MAX];
    uint64_t seed;
    uint32_t tick_hz;
    uint32_t ticks;        /* scenario ticks run */
    bool rough;            /* body_sync_stand_config_t.rough_net */
    uint32_t rest_tick;    /* first tick the host's world was at rest after the last item; UINT32_MAX: never */
    uint32_t guest_count;
    body_sync_guest_metrics_t guests[BODY_SYNC_GUESTS_MAX];
    uint32_t action_count;
    body_sync_action_metrics_t actions[BODY_SYNC_SCENARIO_ACTIONS_MAX];
    /* The scenario's own checks, then the six invariants (BODY_SYNC_EXPECT_FINITE on). */
    uint32_t check_count;
    body_sync_check_metrics_t checks[BODY_SYNC_SCENARIO_EXPECTS_MAX + 6];
    uint32_t sessions_closed; /* seats that left during the run, and why, is in the JSON */
    bool passed; /* every check passed */
} body_sync_report_t;

#ifdef __cplusplus
}
#endif

#endif
