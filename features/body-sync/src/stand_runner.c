#define _CRT_SECURE_NO_WARNINGS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync_cues.h"
#include "features/body_sync/body_sync_stand.h"
#include "features/coop_net/coop_pace.h"
#include "features/coop_net/coop_session.h"
#include "features/net_link/net_link_sim.h"
#include "stand_invariants.h"
#include "stand_logic.h"
#include "stand_testing.h"
#include "stand_world.h"
#include "sync_playback.h"
#include "sync_policy.h"

_Static_assert(STAND_BODIES_MAX == BODY_SYNC_BODIES_MAX, "stand_logic.h repeats the slot count");
_Static_assert(STAND_BODIES_MAX == STAND_INV_BODIES && BODY_SYNC_ENDPOINTS_MAX == STAND_INV_ENDPOINTS, "stand_invariants.h repeats the counts");

/* The rough column (--net rough): every guest path at least 150 ms round trip, a tenth of the
   packets lost and a tenth held back past later ones. */
#define ROUGH_DELAY_MS 75.0f
#define ROUGH_REORDER_MS 30.0f
#define ROUGH_SHARE 0.1f
_Static_assert(STAND_SNAP_MM == SYNC_OFFSET_SNAP_MM, "the stand counts a snap past the seam's render offset reach");
_Static_assert(BODY_SYNC_SEAM_KINDS == BODY_SYNC_TRAFFIC_COUNT, "body_sync_metrics.h repeats the seam's kind count");

enum {
    QUEUE_MAX = 256,
    /* A guest's claims the host holds for one tick: one seat's flood fills only its own. */
    SEAT_CLAIMS_MAX = 64,
    EFFECTS_MAX = 256,
    CUES_MAX = 512, /* cues the run records; one more fails cues_once */
    /* The longest a relayed cue waits for its origin's picture, ticks: the picture trails the
       record lane by the playback delay (6 ticks at 60 Hz) and the state lane's jitter; 30 ticks
       cover both. Past it the cue plays early, counted. */
    CUE_HOLD_TICKS = 30,
    EFFECT_SPAWNS_MAX = STAND_BREAK_SPAWNS_MAX,
    PACKET_MAX = 2048,
    CATCH_UP_MAX = 8,         /* ticks a stalled endpoint runs in one frame when it comes back */
    FLOOD_PER_TICK = 100,     /* about three times the host session's default cap a tick */
    REST_TICKS = 30,          /* 0.5 s of stillness counts as rest */
    STUCK_TICKS = 120,        /* 2 s */
    CONNECT_TICKS_MAX = 600,  /* 10 s for each guest to be seated, and for a late one to hold the table */
    /* Bytes of the host's records a late joiner's session holds while its table travels. */
    RECORD_HOLD_MAX = 1u << 20,
    BLOB_MAX = 65536, /* a `send`'s largest record, the parser's limit */
    KNOCK_FLAG = 1u << 0,     /* seam flag bit the stand gives a knocked mannequin */
    /* An owner's poses kept per body for the playback measures: the deepest a copy plays
       behind (a second before it jumps, the delay, one way) plus the path window. */
    RING_TICKS = 128,
    PATH_TICKS = 30,
};
_Static_assert(BODY_SYNC_ACTIVITY_PUNCH <= 255, "a character's activity is one data byte");
#define REST_SPEED 0.05f
/* A host body that ends this far from where its takeover found it was simulated on. */
#define RESUME_MOVE_M 0.05f
#define REST_OFFSET_M 0.001f
#define REST_OFFSET_RAD 0.002f /* about a tenth of a degree */
#define REST_MOVE_M 1e-4 /* a tenth of a millimetre: no eye sees it, above a pose's float noise */
#define MOVED_M 0.05f
#define OWNER_JUMP_M 0.5f /* an owner's move in one tick past any throw: it was set there */

typedef struct out_queue {
    uint8_t data[QUEUE_MAX][STAND_RECORD_MAX];
    uint8_t size[QUEUE_MAX];
    uint8_t kind[QUEUE_MAX];
    uint32_t head, count;
} out_queue_t;

typedef struct pending_claim {
    uint8_t seat;
    stand_record_t record;
} pending_claim_t;

/* One body's positions on the endpoint that owned it, by that endpoint's tick. */
typedef struct owner_ring {
    body_sync_id_t id;
    uint32_t tag[RING_TICKS]; /* tick + 1 of the entry; 0 empty */
    float position[RING_TICKS][3];
} owner_ring_t;

/* A copy's last playback sample, for its move between two ticks. */
typedef struct copy_track {
    body_sync_id_t id;
    bool valid;
    /* A predicted copy: its physics pose after the last step and after this apply, and the render
       offset then; what the seam moved it beyond its own step is its visible correction. */
    bool self_valid;
    uint32_t ticks_at; /* the endpoint's ticks run then: measured across exactly one */
    float stepped[3], applied[3], offset_at[3];
    /* A body this guest simulates, likewise (sample_local). */
    bool local_valid;
    body_sync_id_t local_id;
    uint32_t local_ticks_at;
    bool local_now;       /* simulated by this guest at the last sample */
    bool applied_copy;    /* a copy at this tick's apply: a claim refused there and taken again in the
                             collect simulated nothing in between, so its move is a copy's */
    float acted[3], acted_rot[4]; /* its pose once the seam and the actions (a claim's take-over) are done */
    float local_stepped[3], local_offset[3];
    float local_stepped_rot[4], local_offset_rot[4];
    bool local_own_offset; /* the seam set its render offset while this side simulated it */
    uint8_t owner;
    bool offset; /* a render offset was set */
    double played; /* owner tick */
    float drawn[3];
    float owner_at[3];
} copy_track_t;

/* One picture of a body across its handovers: the owner it showed at the last sample and what
   it drew then, and the return window open on it. */
typedef struct handover_track {
    body_sync_id_t id;
    bool valid;
    uint8_t seat;
    bool local;
    bool played_valid;
    double played; /* the owner tick a copy showed */
    uint32_t ticks_at;
    float drawn[3];
    bool open;       /* a return window */
    bool settled;    /* the picture has played a host-owned state with no render offset left */
    uint32_t until;  /* ticks_run the window lasts to once settled */
    uint8_t guest;   /* 0-based, the window's attribution */
    uint8_t picture; /* stand_picture_t */
    double worst;
} handover_track_t;

/* What an endpoint keeps across a rejoin: the run's evidence and the network items scheduled on
   it, never its session's state. Every counter the run's checks read lives here. */
typedef struct endpoint_kept {
    uint32_t stall_until, deaf_until, flood_until;
    uint32_t cues_shed[BODY_SYNC_ENDPOINTS_MAX]; /* host: cue records to each guest shed by a full queue */
    uint32_t records_lost; /* other records a full queue could not take: effects_once fails on them */
    uint32_t claim_stale;
    uint32_t cue_echoes, cue_seen, cue_refused; /* body_sync_cues_take's OWN, SEEN and REFUSED */
    uint32_t cue_implausible;                   /* its FAR: a tick far from the picture of its origin */
    uint32_t cue_early; /* played before the picture reached them: pushed out of a full hold or its wait over */
    /* Of the relayed cues played: the most a cue's tick led the picture of its origin (an early
       play), and the most it trailed it (a cue that came after its picture), ticks. */
    double cue_lead_max, cue_late_max;
    bool cue_lead_any;
    uint32_t records_in[STAND_REC_CUE + 1]; /* stand records taken, by type */
    uint32_t cue_reset_drops; /* held cues of a seat that left or joined again, never played */
    double cue_late_from[BODY_SYNC_ENDPOINTS_MAX]; /* host: cue_late_max of each guest's cues it held */
    uint32_t cue_early_from[BODY_SYNC_ENDPOINTS_MAX]; /* cue_early by origin */
    /* A guest: its seams' traffic toward the host in the sessions before this one, summed (the
       most for a maximum); a new seam counts from zero. */
    body_sync_traffic_t seam_before;
} endpoint_kept_t;

typedef struct endpoint {
    bool built;
    bool active; /* seated and its session alive */
    bool joining;        /* a join is due: it connects once the network has a place for it */
    bool late;           /* connected after tick 0: its world waits for the host's table */
    bool awaiting_table;
    uint32_t join_tick;
    uint8_t index; /* endpoint 0 is the host, g its seat */
    stand_world_t *world;
    body_sync_t *sync;
    net_link_t *link;
    coop_session_t *session;
    coop_pace_t pace; /* this endpoint's state packets to each seat, set up at its first send */
    bool paced;
    stand_character_t character; /* the player this endpoint controls */
    stand_character_t others[BODY_SYNC_GUESTS_MAX]; /* the reference run's host: players 1.., local too */
    uint32_t ticks_run;
    uint32_t rate_mhz; /* steps per second of virtual time, millihertz */
    owner_ring_t *rings; /* STAND_BODIES_MAX */
    /* What this endpoint drew of every body after each step, by session tick, and whether it
       drew its own answer then (a predicted copy in its pause, and how that pause began): the
       lag-aligned gap's pictures. */
    owner_ring_t *drawn_rings;
    float (*drawn_turns)[4]; /* STAND_BODIES_MAX x RING_TICKS: the drawn rotations */
    bool ring_any;
    uint32_t ring_newest; /* the session tick of its last recorded step */
    copy_track_t tracks[STAND_BODIES_MAX];
    handover_track_t handover[STAND_BODIES_MAX];
    endpoint_kept_t kept;
    out_queue_t queues[BODY_SYNC_ENDPOINTS_MAX];
    uint16_t view[STAND_BODIES_MAX];
    uint32_t view_count;
    /* sampled per slot */
    uint32_t hist_id[STAND_BODIES_MAX];
    uint8_t hist_n[STAND_BODIES_MAX];
    float prev_pos[STAND_BODIES_MAX][3];   /* the drawn pose last tick */
    float prev_delta[STAND_BODIES_MAX][3]; /* the drawn pose's move last tick */
    float prev_sim[STAND_BODIES_MAX][3];   /* the physics pose last tick */
    float sim_moved[STAND_BODIES_MAX];     /* the physics pose's move this tick, m */
    float drawn_moved[STAND_BODIES_MAX];   /* the drawn pose's move this tick, m */
    uint32_t pending_since[STAND_BODIES_MAX];
    stand_claim_keys_t claimed; /* impact claims this guest sent */
    uint32_t knock_id[STAND_BODIES_MAX];
    uint8_t knock_seen[STAND_BODIES_MAX];
    uint8_t knock_count[STAND_BODIES_MAX];
    uint32_t spawn_id[STAND_BODIES_MAX];
    uint32_t catchup[STAND_BODIES_MAX];      /* consecutive ticks drawn off its physics by the offset */
    body_sync_id_t catchup_id[STAND_BODIES_MAX];
    uint8_t catchup_seat[STAND_BODIES_MAX];  /* on the host: the guest that last owned it, 0 none */
    /* A late joiner: the bodies the host held at its join, watched from their table pose until
       their copies play their owners' first state. */
    bool join_watch[STAND_BODIES_MAX];
    float join_from[STAND_BODIES_MAX][3];
    uint32_t lost_seen[STAND_BODIES_MAX]; /* body_sync_lost_take's count already measured */
    stand_drive_t drives[STAND_BODIES_MAX]; /* every body's last speeds: a driven body's rest */
    float drive_at[STAND_BODIES_MAX][7];   /* a driven body's pose as last noted: its moves are placements */
    bool drive_seen[STAND_BODIES_MAX];
    uint32_t drive_id[STAND_BODIES_MAX];
    uint8_t spawn_count[STAND_BODIES_MAX];
    body_sync_cues_t cues;
    /* Each body's authority as last checked: a move that leaves a body here is checked once. */
    uint16_t seen_number[STAND_BODIES_MAX];
    bool seen_local[STAND_BODIES_MAX];
    uint32_t timeouts_matched; /* claim timeouts matched to a grab that ended refused in their tick */
} endpoint_t;

/* A cue as the stand sees every endpoint at once: who must play it exactly once. */
typedef struct cue_entry {
    body_sync_cue_id_t id;
    uint32_t tick;
    uint8_t due; /* endpoint bits: its maker; the host and the guests seated when the host accepted it */
    uint8_t plays[BODY_SYNC_ENDPOINTS_MAX];
} cue_entry_t;

typedef struct effect {
    stand_effect_t kind;
    uint32_t target;
    uint32_t spawn_count;
    uint32_t spawns[EFFECT_SPAWNS_MAX];
    uint32_t dropped; /* spawns the host could not make: the effect did not happen whole */
} effect_t;

typedef struct action_track {
    bool started;
    bool ended;
    bool awaiting;       /* a guest's grab or hit waits for the host's answer */
    bool measuring;      /* delays are being watched */
    uint32_t start_tick; /* stand tick */
    uint32_t ref_id;
    bool ref_set;
    float ref_pos[BODY_SYNC_ENDPOINTS_MAX][3];
    uint16_t answer_number;
    bool answered_on_host;
    bool shows;    /* moved its character, sent a claim or took effect */
    bool answered; /* a guest claim the host answers */
    bool timed_out; /* a guest's grab the seam's claim limit ended as refused */
    uint8_t seen_mask;
    body_sync_outcome_t outcome;
    int32_t host_ticks, echo_ticks, seen_ticks;
    /* The own action, a walk, grab, punch or throw on its actor's world, in the actor's ticks (its
       seam's): own_ticks from the tick its input lands (own_k) until the actor's picture shows it.
       A walk or a throw shows by its subject's drawn move in a tick: own_from is where it was drawn
       as the input acted (own_acted_k), own_step the move the action's velocity makes in a tick
       (a walk's on the floor plane), own_prior the move the subject made the tick before the input.
       own_hold: where the carry put a grabbed body before the step. */
    bool own;
    body_sync_id_t own_id;
    uint32_t own_k, own_acted_k, own_next_k;
    float own_from[3], own_step[3], own_prior[3], own_hold[3];
    int32_t own_ticks;
    /* A recall or removal of a body a guest simulated: the host's count of that guest's late
       packets of it (body_sync_old_owner_drops) at the move, open until she stopped simulating it
       and the slowest one-way trip more, then what came in. late_seat 0: no window. */
    bool late_open, late_stopped;
    uint8_t late_seat;
    body_sync_id_t late_id;
    uint32_t late_base, late_count, late_stopped_tick;
} action_track_t;

struct body_sync_stand {
    net_link_capture_t *capture;
    body_sync_scene_t scene;
    body_sync_scenario_t scenario;
    uint32_t move_offenders; /* check_moves: one_owner fails on each */
    char move_detail[BODY_SYNC_ERROR_TEXT_MAX];
    bool series;
    bool rough; /* body_sync_stand_config_t.rough_net */
    stand_inv_t inv;
    uint64_t seed;
    uint32_t endpoints;
    net_link_sim_t *sim;
    endpoint_t ep[BODY_SYNC_ENDPOINTS_MAX];
    stand_schedule_t schedule;
    stand_rng_t rng;
    net_link_conditions_t conditions[BODY_SYNC_ENDPOINTS_MAX][2];
    uint32_t cut_until[BODY_SYNC_ENDPOINTS_MAX];
    bool left[BODY_SYNC_ENDPOINTS_MAX]; /* away now: its session ended, or it has not joined yet */
    uint32_t left_tick[BODY_SYNC_ENDPOINTS_MAX];
    uint8_t left_reason[BODY_SYNC_ENDPOINTS_MAX]; /* body_sync_left_reason_t of its last end */
    bool seated[BODY_SYNC_ENDPOINTS_MAX];         /* the host's view: the seat is taken */
    /* The host's record of each guest's seat, by link identity: coop-net hands a seat out, so a
       kept one is the only reason a returning player finds hers where it was. */
    uint8_t seat_first[BODY_SYNC_ENDPOINTS_MAX]; /* the seat her first join took, +1 */
    uint32_t seat_returns[BODY_SYNC_ENDPOINTS_MAX];
    bool seat_moved[BODY_SYNC_ENDPOINTS_MAX]; /* a return took another seat */
    uint8_t seat_taken_by[BODY_SYNC_ENDPOINTS_MAX]; /* a seat numbered like a guest, held by another guest's join: that guest */
    bool seat_kept_left[BODY_SYNC_ENDPOINTS_MAX]; /* her seat's end came flagged kept */
    bool seat_unkept_left[BODY_SYNC_ENDPOINTS_MAX];
    uint8_t seat_kept_reason[BODY_SYNC_ENDPOINTS_MAX];
    /* The bodies a seat owned when it ended, bits by world slot, and the ticks after it in which
       the host still named that seat their owner. */
    bool orphan_gone[BODY_SYNC_ENDPOINTS_MAX];
    uint32_t orphan_owned[BODY_SYNC_ENDPOINTS_MAX];
    float orphan_pose[BODY_SYNC_ENDPOINTS_MAX][STAND_BODIES_MAX][3]; /* the host's copy where the takeover found it */
    /* What the guest's own world had in flight when her link went silent: owned there, in no hand,
       moving. Taken at the cut, since by the timeout everything has landed. */
    bool cut_flight[BODY_SYNC_ENDPOINTS_MAX][STAND_BODIES_MAX];
    uint32_t orphan_ticks[BODY_SYNC_ENDPOINTS_MAX];
    bool orphan_slot[BODY_SYNC_ENDPOINTS_MAX][STAND_BODIES_MAX];
    uint32_t sessions[BODY_SYNC_ENDPOINTS_MAX];   /* sessions each endpoint has opened */
    /* host: a spawned slot's id and template, for a late joiner's table */
    uint32_t spawn_source_id[STAND_BODIES_MAX];
    uint8_t spawn_source[STAND_BODIES_MAX];
    /* `send`: per action, the endpoints whose sessions took it and in which of their sessions,
       and how often each endpoint took it in */
    uint8_t blob_due[BODY_SYNC_SCENARIO_ACTIONS_MAX];
    uint32_t blob_session[BODY_SYNC_SCENARIO_ACTIONS_MAX][BODY_SYNC_ENDPOINTS_MAX];
    uint8_t blob_got[BODY_SYNC_SCENARIO_ACTIONS_MAX][BODY_SYNC_ENDPOINTS_MAX];
    stand_limits_t limits;
    pending_claim_t claims[BODY_SYNC_ENDPOINTS_MAX][SEAT_CLAIMS_MAX];
    uint32_t claim_count[BODY_SYNC_ENDPOINTS_MAX];
    /* The host's guest claims (hits and impacts), per seat: every one that parsed lands in exactly
       one of overflow (its seat's tick queue full), repeat (an impact key judged before), rejected
       (the seam's gate or the stand's limits or rules), idle (accepted, nothing to do) and
       effects; format counts the seat's stand records the parser refused. */
    stand_claim_keys_t judged[BODY_SYNC_ENDPOINTS_MAX];
    uint32_t claims_in[BODY_SYNC_ENDPOINTS_MAX], claims_overflow[BODY_SYNC_ENDPOINTS_MAX], claims_repeat[BODY_SYNC_ENDPOINTS_MAX];
    uint32_t claims_rejected[BODY_SYNC_ENDPOINTS_MAX], claims_idle[BODY_SYNC_ENDPOINTS_MAX], claim_effects[BODY_SYNC_ENDPOINTS_MAX];
    uint32_t claims_format[BODY_SYNC_ENDPOINTS_MAX];
    uint32_t cue_capped[BODY_SYNC_ENDPOINTS_MAX]; /* claims whose cue the host's cap dropped, judged without it */
    uint32_t cue_implausible[BODY_SYNC_ENDPOINTS_MAX]; /* claims the host refused for a cue tick far from its picture */
    uint32_t claims_ended[BODY_SYNC_ENDPOINTS_MAX];
    stand_hand_t hands[STAND_BODIES_MAX]; /* host: per body, its last grab granted (stand_rules_in_throw_flight) */
    effect_t effects[EFFECTS_MAX];
    uint32_t effect_count;
    cue_entry_t cues[CUES_MAX]; /* in the order made, so one origin's run in its sequence order */
    uint32_t cue_count, cue_unrecorded;
    uint32_t cue_last[BODY_SYNC_ENDPOINTS_MAX][BODY_SYNC_ENDPOINTS_MAX]; /* per endpoint and origin: index + 1 of the newest played */
    uint32_t cue_order[BODY_SYNC_ENDPOINTS_MAX]; /* cues played after a newer one of their origin */
    uint32_t start_tick[BODY_SYNC_ENDPOINTS_MAX]; /* body_sync_stand_config_t.start_tick */
    action_track_t actions[BODY_SYNC_SCENARIO_ACTIONS_MAX];
    uint64_t seam_prev[BODY_SYNC_GUESTS_MAX][2][BODY_SYNC_TRAFFIC_COUNT];
    uint32_t now;
    bool ended;
    bool items_done;
    uint32_t done_tick;
    uint32_t flush_over[BODY_SYNC_ENDPOINTS_MAX]; /* per guest, both directions */
    uint32_t rest_run;
    uint32_t rest_tick;
    bool started;
    float start_position[STAND_BODIES_MAX][3]; /* the host's, at the first tick: `expect moved` */
    /* The host's ids at the first tick: `expect effect` names a scene body whose slot a break frees
       for its spawns. */
    uint32_t start_id[STAND_BODIES_MAX];
    /* `expect pace`: a reference run is the host's world alone with every player local and no
       network, the players other than `ref_walker` acting `ref_shift` ticks late; per check, the
       walk's progress (its start distance less the nearest it came) by tick since it started. */
    bool local;
    uint32_t ref_shift;
    uint8_t ref_walker;
    /* `expect moved ... solo`: the travel of each scene body in one reference run with every
       player on time, run once the first such check is evaluated; negative: gone or never run. */
    bool solo_ran;
    double solo_travel[STAND_BODIES_MAX];
    float *pace[BODY_SYNC_SCENARIO_EXPECTS_MAX];
    uint32_t pace_len[BODY_SYNC_SCENARIO_EXPECTS_MAX];
    bool pace_checked[BODY_SYNC_SCENARIO_EXPECTS_MAX]; /* the ended run's verdict, kept: each costs up to lag + 1 reference runs */
    body_sync_check_metrics_t pace_check[BODY_SYNC_SCENARIO_EXPECTS_MAX];
    bool pace_closed[BODY_SYNC_SCENARIO_EXPECTS_MAX]; /* its walk ended: the last sample is in */
    float pace_start[BODY_SYNC_SCENARIO_EXPECTS_MAX], pace_best[BODY_SYNC_SCENARIO_EXPECTS_MAX];
    /* `expect held`: a bit per player another endpoint showed the body in her hand, and the player
       plus one whose hand every endpoint showed it in at one tick, and that tick. */
    uint8_t held_shown[BODY_SYNC_SCENARIO_EXPECTS_MAX], held_all[BODY_SYNC_SCENARIO_EXPECTS_MAX];
    uint32_t held_tick[BODY_SYNC_SCENARIO_EXPECTS_MAX];
    float one_way_max_ms;  /* the slowest one-way path the run set, jitter and reordering included */
    uint32_t frozen_max; /* ticks: the longest cut, stall or deafness the run set */
    stand_metrics_t metrics;
    body_sync_report_t report;
    uint8_t packet[PACKET_MAX];
    uint8_t table[BODY_SYNC_TABLE_MAX];
    /* Why each endpoint's last table was refused, by the host's write or the joiner's apply: the
       reason a late join ends, in its close. */
    char table_why[BODY_SYNC_ENDPOINTS_MAX][BODY_SYNC_ERROR_TEXT_MAX];
    uint8_t blob[BLOB_MAX];
};

static void error_text(body_sync_error_t *error, uint32_t line, const char *text) {
    if (error) {
        error->line = line;
        snprintf(error->text, sizeof(error->text), "%s", text);
    }
}

/* ---- small helpers ---- */

static bool is_host_ep(const endpoint_t *ep) { return ep->index == BODY_SYNC_ENDPOINT_HOST; }

static uint32_t character_slot(const body_sync_stand_t *st, uint32_t player) { return st->scene.body_count + player; }

/* An unbound body's slot holds no grab: a body bound there later was never in that hand. */
static void forget_hand(body_sync_stand_t *st, body_sync_id_t id) {
    uint32_t slot = body_sync_id_slot(id);
    if (slot < STAND_BODIES_MAX) {
        st->hands[slot] = (stand_hand_t){0};
    }
}

/* The character `player` drives on `ep`: its own, or on the reference run's host any player's. */
static stand_character_t *player_character(body_sync_stand_t *st, endpoint_t *ep, uint8_t player) {
    if (player == ep->index) {
        return &ep->character;
    }
    return st->local && is_host_ep(ep) && player >= 1u && player <= st->scenario.guests ? &ep->others[player - 1u] : NULL;
}

static body_sync_id_t body_id_by_name(const body_sync_stand_t *st, const endpoint_t *ep, const char *name) {
    uint32_t index = body_sync_scene_find_body(&st->scene, name);
    return index == UINT32_MAX ? BODY_SYNC_ID_NONE : stand_world_id(ep->world, index);
}

static cue_entry_t *cue_find(body_sync_stand_t *st, body_sync_cue_id_t id) {
    for (uint32_t i = st->cue_count; i-- > 0;) {
        if (st->cues[i].id.origin == id.origin && st->cues[i].id.sequence == id.sequence) {
            return &st->cues[i];
        }
    }
    return NULL;
}

/* Takes the oldest cue record out of the queue to `seat`. The cue stays owed: a guest that never
   plays it fails cues_once, so a congested run cannot pass on lost cues. */
static bool shed_cue(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat) {
    out_queue_t *q = &ep->queues[seat];
    for (uint32_t i = 0; i < q->count; i++) {
        uint32_t at = (q->head + i) % QUEUE_MAX;
        if (q->kind[at] != BODY_SYNC_STAND_KIND_CUE) {
            continue;
        }
        for (uint32_t k = i; k + 1u < q->count; k++) {
            uint32_t to = (q->head + k) % QUEUE_MAX, from = (q->head + k + 1u) % QUEUE_MAX;
            memcpy(q->data[to], q->data[from], STAND_RECORD_MAX);
            q->size[to] = q->size[from];
            q->kind[to] = q->kind[from];
        }
        q->count--;
        ep->kept.cues_shed[seat]++;
        return true;
    }
    return false;
}

/* Cues give way: a full queue sheds its oldest cue for any other record, and a cue that finds it
   full of others is shed itself, both counted and still owed (cues_once fails on them). Any other
   record that still does not fit is lost and counted, and effects_once fails on it. */
static bool queue_record(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat, const stand_record_t *record) {
    out_queue_t *q = &ep->queues[seat];
    if (q->count >= QUEUE_MAX && record->type != STAND_REC_CUE) {
        shed_cue(st, ep, seat);
    }
    if (q->count >= QUEUE_MAX) {
        if (record->type == STAND_REC_CUE) {
            ep->kept.cues_shed[seat]++;
        } else {
            ep->kept.records_lost++;
        }
        return false;
    }
    uint32_t at = (q->head + q->count) % QUEUE_MAX;
    q->size[at] = (uint8_t)stand_record_encode(record, q->data[at], STAND_RECORD_MAX);
    q->kind[at] = (uint8_t)stand_record_kind(record->type);
    q->count++;
    return true;
}

static void broadcast(body_sync_stand_t *st, const stand_record_t *record) {
    endpoint_t *host = &st->ep[0];
    for (uint32_t g = 1; g < st->endpoints; g++) {
        if (st->seated[g] && st->ep[g].active) {
            queue_record(st, host, (uint8_t)g, record);
        }
    }
}

static bool queue_room(const endpoint_t *ep, uint8_t seat) { return ep->queues[seat].count < QUEUE_MAX; }

/* ---- cues ---- */

static void cue_play(body_sync_stand_t *st, const endpoint_t *ep, body_sync_cue_id_t id) {
    cue_entry_t *e = cue_find(st, id);
    if (!e) {
        st->cue_unrecorded++;
        return;
    }
    e->plays[ep->index] = (uint8_t)(e->plays[ep->index] < 255 ? e->plays[ep->index] + 1 : 255);
    uint32_t index = (uint32_t)(e - st->cues) + 1u;
    uint32_t *last = &st->cue_last[ep->index][id.origin];
    if (*last > index) {
        st->cue_order[ep->index]++;
    } else {
        *last = index;
    }
}

/* `ep` makes a cue at its own `tick` and plays it at once, a guest's ahead of the host's answer. */
static bool cue_make(body_sync_stand_t *st, endpoint_t *ep, uint32_t tick, body_sync_cue_id_t *id) {
    if (!body_sync_cues_make(&ep->cues, tick, id)) {
        return false;
    }
    if (st->cue_count < CUES_MAX) {
        cue_entry_t *e = &st->cues[st->cue_count++];
        memset(e, 0, sizeof(*e));
        e->id = *id;
        e->tick = tick;
        e->due = (uint8_t)(1u << ep->index);
    }
    cue_play(st, ep, *id);
    return true;
}

/* The tick this endpoint's picture of `origin` shows, its playback timeline with or without a
   copy of its character (body_sync_seat_playback): in `origin`'s own count, except on a guest for
   another guest, whose timeline is relayed on the host's clock line for her. False while unknown. */
static bool origin_picture(const body_sync_stand_t *st, const endpoint_t *ep, uint8_t origin, double *tick) {
    (void)st;
    return body_sync_seat_playback(ep->sync, origin, tick);
}

/* The same picture as body_sync_cues_take judges a cue's tick against: its whole ticks, in the
   count the cue's tick is in. A guest's picture of another guest plays on the host's clock line
   for that guest, the count the host relays her cues on, whatever tick each seat counts from. */
static body_sync_cue_picture_t cue_picture(const body_sync_stand_t *st, const endpoint_t *ep, uint8_t origin) {
    double tick;
    if (!origin_picture(st, ep, origin, &tick) || !(tick >= 0.0 && tick < 4294967296.0)) {
        return (body_sync_cue_picture_t){.known = false};
    }
    return (body_sync_cue_picture_t){.known = true, .tick = (uint32_t)tick};
}

static void cue_release(body_sync_stand_t *st, endpoint_t *ep, const body_sync_cue_held_t *h, bool early) {
    double picture;
    if (origin_picture(st, ep, h->id.origin, &picture)) {
        /* Both lie on one 32-bit circle: the lead is the shorter way round. */
        double lead = (double)h->tick - picture;
        lead += lead > 2147483648.0 ? -4294967296.0 : lead < -2147483648.0 ? 4294967296.0 : 0.0;
        ep->kept.cue_lead_max = !ep->kept.cue_lead_any || lead > ep->kept.cue_lead_max ? lead : ep->kept.cue_lead_max;
        ep->kept.cue_late_max = -lead > ep->kept.cue_late_max ? -lead : ep->kept.cue_late_max;
        ep->kept.cue_lead_any = true;
        if (is_host_ep(ep) && h->id.origin < BODY_SYNC_ENDPOINTS_MAX && -lead > ep->kept.cue_late_from[h->id.origin]) {
            ep->kept.cue_late_from[h->id.origin] = -lead;
        }
    }
    ep->kept.cue_early += early ? 1u : 0u;
    if (early && h->id.origin < BODY_SYNC_ENDPOINTS_MAX) {
        ep->kept.cue_early_from[h->id.origin]++;
    }
    cue_play(st, ep, h->id);
}

/* A relayed cue plays when this endpoint's picture of its origin reaches its tick, so it stays in
   step with what is drawn and in its origin's order (body_sync_cues_hold); an origin's full hold
   plays its own oldest early. */
static void cue_hold(body_sync_stand_t *st, endpoint_t *ep, body_sync_cue_id_t id, uint32_t tick) {
    body_sync_cue_held_t pushed;
    if (body_sync_cues_hold(&ep->cues, id, tick, st->now, &pushed)) {
        cue_release(st, ep, &pushed, true);
    }
}

/* A seat that left or joined again counts anew: its held cues are an old session's and never
   play among the new one's. They are owed no more, and counted. */
static void cue_seat_reset(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat) {
    const body_sync_cue_held_t *held;
    uint32_t count = body_sync_cues_held(&ep->cues, seat, &held);
    for (uint32_t i = 0; i < count; i++) {
        cue_entry_t *e = cue_find(st, held[i].id);
        if (e) {
            e->due &= (uint8_t)~(1u << ep->index);
        }
        ep->kept.cue_reset_drops++;
    }
    body_sync_cues_reset(&ep->cues, seat);
}

/* After apply: the cues whose picture has come play; one that waited CUE_HOLD_TICKS plays early. */
static void cue_release_due(body_sync_stand_t *st, endpoint_t *ep) {
    for (uint8_t origin = 0; origin < st->endpoints; origin++) {
        body_sync_cue_picture_t picture = cue_picture(st, ep, origin);
        body_sync_cue_held_t h;
        bool early;
        while (body_sync_cues_release(&ep->cues, origin, picture, st->now, CUE_HOLD_TICKS, &h, &early)) {
            cue_release(st, ep, &h, early);
        }
    }
}

/* The host plays a cue it made or accepted and sends the same id to every seated guest, its
   origin among them: the origin's window knows it as its own. A guest's cue, at `tick` of her own
   count, the host holds on its picture of her and relays on its clock line for her, the count
   every guest's picture of her runs on. */
static void cue_relay(body_sync_stand_t *st, body_sync_cue_id_t id, uint32_t tick, stand_cue_kind_t kind, body_sync_id_t target) {
    endpoint_t *host = &st->ep[0];
    cue_entry_t *e = cue_find(st, id);
    if (e) {
        e->due |= 1u;
    }
    if (id.origin != BODY_SYNC_SEAT_HOST) {
        cue_hold(st, host, id, tick);
    }
    uint32_t line = 0;
    bool line_known = body_sync_seat_line_tick(host->sync, id.origin, tick, &line);
    uint32_t relayed = body_sync_cues_relay_tick(&host->cues, id.origin, line_known, line, coop_session_tick(host->session));
    stand_record_t r = {.type = STAND_REC_CUE, .target = target, .cue_origin = id.origin, .cue = id.sequence, .tick = relayed, .cue_kind = (uint8_t)kind};
    for (uint32_t g = 1; g < st->endpoints; g++) {
        if (st->seated[g] && st->ep[g].active) {
            if (e) {
                e->due |= (uint8_t)(1u << g);
            }
            queue_record(st, host, (uint8_t)g, &r);
        }
    }
}

static body_sync_cue_verdict_t cue_take(const body_sync_stand_t *st, endpoint_t *ep, uint8_t from, body_sync_cue_id_t id, uint32_t tick) {
    return body_sync_cues_take(&ep->cues, from, id, tick, coop_session_tick(ep->session), cue_picture(st, ep, id.origin));
}

static void pose_of(const endpoint_t *ep, uint32_t slot, float position[3], float rotation[4]) {
    stand_world_pose(ep->world, slot, position, rotation);
}

/* The drawn pose: physics plus the seam's render offset. */
static void drawn_pose(const endpoint_t *ep, uint32_t slot, float position[3], float rotation[4]) {
    stand_world_pose(ep->world, slot, position, rotation);
    float offset[3], turn[4];
    body_sync_id_t id = stand_world_id(ep->world, slot);
    if (body_sync_render_offset(ep->sync, id, offset, turn)) {
        stand_quat_mul(turn, rotation, rotation);
        for (int i = 0; i < 3; i++) {
            position[i] += offset[i];
        }
    }
}

static void rebuild_view(endpoint_t *ep) {
    ep->view_count = 0;
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        if (ep->world->slots[slot].live) {
            ep->view[ep->view_count++] = (uint16_t)slot;
        }
    }
}

static stand_target_t target_of(const body_sync_stand_t *st, const endpoint_t *ep, body_sync_id_t id) {
    stand_target_t t;
    memset(&t, 0, sizeof(t));
    stand_slot_t *s = stand_world_slot(ep->world, id);
    if (!s) {
        return t;
    }
    t.live = true;
    t.character = s->character;
    t.desc = s->character ? NULL : &s->desc;
    t.knocked = s->knocked || (body_sync_flags(ep->sync, id) & KNOCK_FLAG) != 0;
    body_sync_authority_t a;
    if (body_sync_authority(ep->sync, id, &a)) {
        t.host_simulates = a.seat == BODY_SYNC_SEAT_HOST;
        t.held = a.holder != BODY_SYNC_ID_NONE;
    } else {
        t.host_simulates = true;
    }
    float rot[4];
    pose_of(ep, body_sync_id_slot(id), t.position, rot);
    (void)st;
    return t;
}

/* ---- host effects ---- */

static effect_t *new_effect(body_sync_stand_t *st, stand_effect_t kind, uint32_t target) {
    if (st->effect_count >= EFFECTS_MAX) {
        return NULL;
    }
    effect_t *e = &st->effects[st->effect_count++];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    e->target = target;
    return e;
}

static void spawn_on_host(body_sync_stand_t *st, effect_t *effect, uint8_t source, const float position[3], const float rotation[4],
                          const float velocity[3]) {
    endpoint_t *host = &st->ep[0];
    uint32_t slot = stand_world_free_slot(host->world);
    uint16_t generation = slot == UINT32_MAX ? 0 : (uint16_t)(host->world->slots[slot].generation + 1u);
    generation = generation == 0 ? 1 : generation;
    body_sync_id_t id = slot == UINT32_MAX ? BODY_SYNC_ID_NONE : body_sync_id_make(slot, generation);
    const float angular[3] = {0.0f, 0.0f, 0.0f};
    if (!id || source >= st->scene.template_count ||
        !stand_world_spawn(host->world, id, &st->scene.templates[source], position, rotation, velocity, angular)) {
        /* The validator keeps the worst case within the free slots; a failure still shows. */
        if (effect) {
            effect->dropped++;
        }
        return;
    }
    body_sync_bind_t bind = {.body = host->world->slots[slot].body, .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    body_sync_bind(host->sync, id, &bind);
    st->spawn_source_id[slot] = id;
    st->spawn_source[slot] = source;
    if (effect && effect->spawn_count < EFFECT_SPAWNS_MAX) {
        effect->spawns[effect->spawn_count++] = id;
    } else if (effect) {
        effect->dropped++;
    }
    stand_record_t r = {.type = STAND_REC_SPAWN, .target = id, .source = source};
    memcpy(r.position, position, sizeof(r.position));
    memcpy(r.rotation, rotation, sizeof(r.rotation));
    memcpy(r.velocity, velocity, sizeof(r.velocity));
    broadcast(st, &r);
}

static void drop_if_held(endpoint_t *ep, body_sync_id_t id) {
    for (uint32_t p = 0; p <= BODY_SYNC_GUESTS_MAX; p++) {
        stand_character_t *c = p == 0 ? &ep->character : &ep->others[p - 1u];
        if (c->held == id) {
            c->held = BODY_SYNC_ID_NONE;
            c->held_heavy = false;
        }
    }
}

static void break_on_host(body_sync_stand_t *st, body_sync_id_t id) {
    endpoint_t *host = &st->ep[0];
    stand_slot_t *s = stand_world_slot(host->world, id);
    if (!s) {
        return;
    }
    body_sync_body_desc_t desc = s->desc;
    float position[3], rotation[4];
    pose_of(host, body_sync_id_slot(id), position, rotation);
    effect_t *effect = new_effect(st, STAND_EFFECT_BREAK, id);
    drop_if_held(host, id);
    body_sync_unbind(host->sync, id);
    forget_hand(st, id);
    stand_world_remove(host->world, id);
    stand_record_t removal = {.type = STAND_REC_REMOVE, .target = id};
    broadcast(st, &removal);
    for (uint32_t i = 0; i < desc.contents_count; i++) {
        uint8_t source = (uint8_t)(desc.contents_first + i);
        float at[3], turn[4];
        stand_rules_content(&st->scene.templates[source], position, rotation, at, turn);
        const float still[3] = {0.0f, 0.0f, 0.0f};
        spawn_on_host(st, effect, source, at, turn, still);
    }
    for (uint32_t i = 0; i < desc.debris_count; i++) {
        float at[3], velocity[3];
        stand_rules_debris(&st->rng, &desc, position, rotation, at, velocity);
        spawn_on_host(st, effect, desc.debris_template, at, rotation, velocity);
    }
}

/* What an effect did on the host: refused, accepted with nothing to do (no effect, a push of a
   body the host does not simulate), or done. */
typedef enum applied {
    APPLIED_REFUSED = 0,
    APPLIED_IDLE,
    APPLIED_DONE,
} applied_t;

static applied_t apply_effect(body_sync_stand_t *st, stand_effect_t effect, body_sync_id_t target, const float origin[3]) {
    endpoint_t *host = &st->ep[0];
    stand_slot_t *s = stand_world_slot(host->world, target);
    if (!s) {
        return APPLIED_REFUSED;
    }
    const body_sync_character_tuning_t *t = &st->scene.character;
    switch (effect) {
    case STAND_EFFECT_KNOCK:
        if (!body_sync_is_local(host->sync, target)) {
            return APPLIED_REFUSED;
        }
        stand_world_knock(host->world, body_sync_id_slot(target), origin, t->knock_speed);
        body_sync_set_flags(host->sync, target, (uint8_t)(body_sync_flags(host->sync, target) | KNOCK_FLAG));
        /* A felled mannequin falls on whoever simulates it next, a route's included. */
        body_sync_set_base_motion(host->sync, target, false);
        new_effect(st, STAND_EFFECT_KNOCK, target);
        return APPLIED_DONE;
    case STAND_EFFECT_BREAK:
        break_on_host(st, target);
        return APPLIED_DONE;
    case STAND_EFFECT_PUSH:
        if (!body_sync_is_local(host->sync, target)) {
            return APPLIED_IDLE;
        }
        stand_world_push(host->world, body_sync_id_slot(target), origin, t->punch_push);
        return APPLIED_DONE;
    case STAND_EFFECT_NONE:
        return APPLIED_IDLE;
    }
    return APPLIED_REFUSED;
}

/* ---- actions ---- */

static action_track_t *track_of(body_sync_stand_t *st, int32_t index) {
    return index >= 0 && (uint32_t)index < st->scenario.action_count ? &st->actions[index] : NULL;
}

static void set_outcome(body_sync_stand_t *st, int32_t index, body_sync_outcome_t outcome) {
    action_track_t *a = track_of(st, index);
    if (a) {
        a->outcome = outcome;
    }
}

static void begin_measure(body_sync_stand_t *st, int32_t index, body_sync_id_t ref) {
    action_track_t *a = track_of(st, index);
    if (!a) {
        return;
    }
    a->measuring = true;
    a->ref_id = ref;
    a->ref_set = false;
    a->seen_mask = 0;
    a->host_ticks = a->echo_ticks = a->seen_ticks = -1;
    if (st->scenario.actions[index].player == BODY_SYNC_ENDPOINT_HOST) {
        a->host_ticks = 0;
        a->echo_ticks = 0;
    }
}

static void finish_action(body_sync_stand_t *st, endpoint_t *ep, int32_t index, body_sync_outcome_t outcome) {
    action_track_t *a = track_of(st, index);
    if (a && !a->ended) {
        a->ended = true;
        if (outcome != BODY_SYNC_OUTCOME_PENDING) {
            a->outcome = outcome;
        }
    }
    uint8_t player = st->scenario.actions[index].player;
    (void)ep;
    if (stand_schedule_active(&st->schedule, player) == index) {
        stand_schedule_end(&st->schedule, player);
    }
}

static void target_point(body_sync_stand_t *st, endpoint_t *ep, const body_sync_target_t *target, float out[3], body_sync_id_t *id) {
    *id = BODY_SYNC_ID_NONE;
    if (target->is_body) {
        *id = body_id_by_name(st, ep, target->body);
        if (*id) {
            float rot[4];
            pose_of(ep, body_sync_id_slot(*id), out, rot);
            return;
        }
    }
    memcpy(out, target->point, sizeof(float) * 3);
}

static uint32_t late_so_far(const body_sync_stand_t *st, const action_track_t *t) {
    uint32_t now = body_sync_old_owner_drops(st->ep[0].sync, t->late_id, t->late_seat);
    return now > t->late_base ? now - t->late_base : 0u; /* a slot bound again starts its count over */
}

static void close_late(body_sync_stand_t *st, action_track_t *t) {
    if (t->late_open) {
        t->late_open = false;
        t->late_count = late_so_far(st, t);
    }
}

/* Opened before the move, while the host still names the guest that simulates the body. A new
   window of the same guest and body ends the one before, so no late packet counts twice. */
static void open_late(body_sync_stand_t *st, int32_t index, body_sync_id_t id) {
    body_sync_authority_t a;
    if (!body_sync_authority(st->ep[0].sync, id, &a) || a.seat == BODY_SYNC_SEAT_HOST || a.seat >= st->endpoints) {
        return;
    }
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        if (st->actions[i].late_seat == a.seat && st->actions[i].late_id == id) {
            close_late(st, &st->actions[i]);
        }
    }
    action_track_t *t = &st->actions[index];
    t->late_open = true;
    t->late_stopped = false;
    t->late_seat = a.seat;
    t->late_id = id;
    t->late_base = body_sync_old_owner_drops(st->ep[0].sync, id, a.seat);
}

/* Packets the old owner sent before it stopped simulating the body reach the host within the
   slowest one-way trip, a cut, stall or deafness included. */
static void watch_late(body_sync_stand_t *st) {
    uint32_t way = (uint32_t)ceilf(st->one_way_max_ms * (float)BODY_SYNC_TICK_HZ / 1000.0f) + st->frozen_max + 2u;
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        action_track_t *t = &st->actions[i];
        if (!t->late_open) {
            continue;
        }
        endpoint_t *ep = &st->ep[t->late_seat];
        if (!t->late_stopped && (!ep->active || !stand_world_slot(ep->world, t->late_id) || !body_sync_is_local(ep->sync, t->late_id))) {
            t->late_stopped = true;
            t->late_stopped_tick = st->now;
        }
        if (t->late_stopped && st->now >= t->late_stopped_tick + way) {
            close_late(st, t);
        }
    }
}

/* A guest's late packets over every window, an open one's so far: a report taken mid-run counts
   what came in until then. */
static uint32_t late_drops_of(const body_sync_stand_t *st, uint8_t seat) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        const action_track_t *t = &st->actions[i];
        n += t->late_seat != seat ? 0u : t->late_open ? late_so_far(st, t) : t->late_count;
    }
    return n;
}

/* p0's recall and removal: the host's own rule over a body whoever owns it. A recall is the
   forced move to the host, then a placement at rest; the seam's number moves, so the old owner's
   late states and claims are dropped. A removal is a break with nothing left behind. */
static const char *body_label(const body_sync_stand_t *st, uint32_t slot, char *buffer, size_t size);

static void check_moves(body_sync_stand_t *st, endpoint_t *ep) {
    for (uint32_t slot = 0; ep->built && slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *s = &ep->world->slots[slot];
        body_sync_authority_t a;
        body_sync_id_t id = s->live ? stand_world_id(ep->world, slot) : BODY_SYNC_ID_NONE;
        if (!id || !body_sync_authority(ep->sync, id, &a)) {
            continue;
        }
        bool local = body_sync_is_local(ep->sync, id);
        bool moved = local != ep->seen_local[slot] || a.number != ep->seen_number[slot];
        ep->seen_local[slot] = local;
        ep->seen_number[slot] = a.number;
        bool kinematic = b3Body_GetType(s->body) == b3_kinematicBody;
        if (!moved || !local || kinematic == (a.holder != BODY_SYNC_ID_NONE || a.base_kinematic)) {
            continue;
        }
        char name[32];
        if (st->move_offenders++ == 0) {
            snprintf(st->move_detail, sizeof(st->move_detail), "endpoint %u %s: %s after a move of authority at tick %u", ep->index,
                     body_label(st, slot, name, sizeof(name)),
                     kinematic ? "kinematic with no holder and a dynamic base" : "dynamic with a holder or a kinematic base",
                     st->now);
        }
    }
}

static void host_rule(body_sync_stand_t *st, endpoint_t *ep, int32_t index) {
    const body_sync_action_t *a = &st->scenario.actions[index];
    action_track_t *track = &st->actions[index];
    uint32_t scene_index = body_sync_scene_find_body(&st->scene, a->target.body);
    body_sync_id_t id = body_id_by_name(st, ep, a->target.body);
    stand_slot_t *s = id ? stand_world_slot(ep->world, id) : NULL;
    if (!s || s->character) {
        finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
        return;
    }
    if (!st->local) {
        open_late(st, index, id);
    }
    if (a->verb == BODY_SYNC_VERB_REMOVE) {
        drop_if_held(ep, id);
        body_sync_unbind(ep->sync, id);
        if (is_host_ep(ep)) {
            forget_hand(st, id);
        }
        stand_world_remove(ep->world, id);
        stand_record_t removal = {.type = STAND_REC_REMOVE, .target = id};
        broadcast(st, &removal);
    } else {
        if (body_sync_assign(ep->sync, id, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE) != BODY_SYNC_OK) {
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
            return;
        }
        check_moves(st, ep);
        /* A carrier on the host lets go too: the recall takes it out of every hand. */
        drop_if_held(ep, id);
        body_sync_set_holder(ep->sync, id, BODY_SYNC_ID_NONE);
        const body_sync_body_desc_t *home = &st->scene.bodies[scene_index];
        const float *at = a->has_home ? a->home : home->position;
        body_sync_authority_t now;
        body_sync_authority(ep->sync, id, &now);
        b3Body_SetType(s->body, now.base_kinematic ? b3_kinematicBody : b3_dynamicBody);
        stand_world_set_held(ep->world, body_sync_id_slot(id), false, 0);
        b3Body_SetTransform(s->body, (b3Vec3){at[0], at[1], at[2]}, (b3Quat){{home->rotation[0], home->rotation[1], home->rotation[2]}, home->rotation[3]});
        b3Body_SetLinearVelocity(s->body, (b3Vec3){0.0f, 0.0f, 0.0f});
        b3Body_SetAngularVelocity(s->body, (b3Vec3){0.0f, 0.0f, 0.0f});
        b3Body_SetAwake(s->body, true);
        body_sync_teleported(ep->sync, id);
        body_sync_authority_t auth;
        body_sync_authority(ep->sync, id, &auth);
        track->answer_number = auth.number;
    }
    begin_measure(st, index, id);
    track->shows = true;
    track->answered_on_host = true;
    finish_action(st, ep, index, BODY_SYNC_OUTCOME_DONE);
}

/* An `on` action's event: it starts its delay after `tick` (the firing endpoint's), and the run's
   items are not over until it has run. */
static void fire_trigger(body_sync_stand_t *st, uint32_t index, uint32_t tick) {
    if (st->schedule.fired[index] != 0) {
        return;
    }
    stand_schedule_fire(&st->schedule, index, tick);
    st->items_done = false;
}

static const char *scene_name(const body_sync_stand_t *st, uint32_t slot) {
    return slot < st->scene.body_count ? st->scene.bodies[slot].name : "";
}

/* `on pN <agent> contact <body>`, judged by stand_trigger_contact for each hit on this world. */
static void fire_contacts(body_sync_stand_t *st, endpoint_t *ep) {
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        const body_sync_action_t *a = &st->scenario.actions[i];
        if (a->trigger != BODY_SYNC_TRIGGER_CONTACT || st->schedule.fired[i] != 0) {
            continue;
        }
        for (uint32_t k = 0; k < ep->world->hit_count && st->schedule.fired[i] == 0; k++) {
            const stand_hit_t *h = &ep->world->hits[k];
            for (int side = 0; side < 2; side++) {
                uint32_t mine = side ? h->slot_b : h->slot_a, touched = side ? h->slot_a : h->slot_b;
                body_sync_id_t mid = stand_world_id(ep->world, mine);
                if (stand_trigger_contact(a, ep->index, st->local, scene_name(st, mine), mid && body_sync_is_local(ep->sync, mid),
                                          scene_name(st, touched))) {
                    fire_trigger(st, i, ep->ticks_run);
                    break;
                }
            }
        }
    }
}

static bool drawn_at(const owner_ring_t *r, body_sync_id_t id, uint32_t k, float out[3]) {
    if (r->id != id || r->tag[k % RING_TICKS] != k + 1u) {
        return false;
    }
    memcpy(out, r->position[k % RING_TICKS], sizeof(float) * 3);
    return true;
}

/* The own action starts in the tick its input lands, on its actor's world (the seam's tick). */
static void own_start(body_sync_stand_t *st, endpoint_t *ep, action_track_t *track, int32_t index, body_sync_id_t id) {
    (void)st;
    (void)index;
    uint32_t k = coop_session_tick(ep->session);
    track->own = true;
    track->own_id = id;
    track->own_acted_k = k;
    track->own_k = track->own_next_k = k;
}

/* A walk or a throw: its subject as drawn when the input acts, the move its velocity `v` makes in a
   tick, and the move it made the tick before the input (none known: at rest, as a scene starts). */
static void own_motion(body_sync_stand_t *st, endpoint_t *ep, action_track_t *track, int32_t index, body_sync_id_t id, const float v[3]) {
    own_start(st, ep, track, index, id);
    float rot[4], a[3], b[3];
    drawn_pose(ep, body_sync_id_slot(id), track->own_from, rot);
    const owner_ring_t *r = &ep->drawn_rings[body_sync_id_slot(id)];
    bool known = track->own_k >= 2u && drawn_at(r, id, track->own_k - 1u, a) && drawn_at(r, id, track->own_k - 2u, b);
    for (int i = 0; i < 3; i++) {
        track->own_step[i] = v[i] * STAND_DT;
        track->own_prior[i] = known ? a[i] - b[i] : 0.0f;
    }
}

static body_sync_outcome_t blob_send(body_sync_stand_t *st, endpoint_t *ep, int32_t index);

static void start_action(body_sync_stand_t *st, endpoint_t *ep, int32_t index) {
    const body_sync_action_t *a = &st->scenario.actions[index];
    action_track_t *track = &st->actions[index];
    stand_character_t *c = player_character(st, ep, a->player);
    track->started = true;
    track->start_tick = st->now;
    track->own = false;
    track->own_ticks = -1;
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        if (st->scenario.actions[i].trigger == BODY_SYNC_TRIGGER_ACTION && st->scenario.actions[i].trigger_action == (uint32_t)index) {
            fire_trigger(st, i, ep->ticks_run);
        }
    }
    body_sync_id_t me = stand_world_id(ep->world, c->slot);
    float point[3];
    body_sync_id_t id;
    switch (a->verb) {
    case BODY_SYNC_VERB_SEND:
        finish_action(st, ep, index, blob_send(st, ep, index));
        return;
    case BODY_SYNC_VERB_WALK:
        target_point(st, ep, &a->target, point, &id);
        if (a->target.is_body && !id) {
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
            return;
        }
        stand_character_walk(c, ep->world, point[0], point[2], id, a->speed);
        {
            /* A walk's first step is never its last to a point (one that close has arrived,
               STAND_ARRIVE_M), so it sets the full speed toward the target. */
            float from[3], rot[4], v[3] = {0.0f, 0.0f, 0.0f};
            drawn_pose(ep, c->slot, from, rot);
            float dx = point[0] - from[0], dz = point[2] - from[2], d = sqrtf(dx * dx + dz * dz);
            if (d > 1e-6f) {
                v[0] = dx / d * stand_character_walk_speed(c, ep->world);
                v[2] = dz / d * stand_character_walk_speed(c, ep->world);
            }
            own_motion(st, ep, track, index, me, v);
        }
        begin_measure(st, index, me);
        return;
    case BODY_SYNC_VERB_WAIT:
        stand_character_wait(c, a->wait_ticks);
        if (a->wait_ticks == 0) {
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_DONE);
        }
        return;
    case BODY_SYNC_VERB_PUNCH:
        id = a->target.is_body ? body_id_by_name(st, ep, a->target.body) : BODY_SYNC_ID_NONE;
        stand_character_punch(c, ep->world, id);
        own_start(st, ep, track, index, me);
        return;
    case BODY_SYNC_VERB_GRAB: {
        stand_character_stop(c, ep->world);
        id = body_id_by_name(st, ep, a->target.body);
        stand_slot_t *s = id ? stand_world_slot(ep->world, id) : NULL;
        if (!s || c->held || !(s->desc.flags & BODY_SYNC_BODY_GRABBABLE) || s->character ||
            !stand_character_in_reach(c, ep->world, body_sync_id_slot(id))) {
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
            return;
        }
        if (is_host_ep(ep)) {
            float mine[3];
            stand_character_position(c, ep->world, mine);
            stand_target_t t = target_of(st, ep, id);
            if (!stand_rules_grab(&t, mine, st->scene.character.reach)) {
                finish_action(st, ep, index, BODY_SYNC_OUTCOME_REFUSED);
                return;
            }
        }
        if (body_sync_claim(ep->sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE) != BODY_SYNC_OK) {
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
            return;
        }
        check_moves(st, ep);
        stand_character_attach(c, ep->world, id);
        body_sync_set_holder(ep->sync, id, me);
        begin_measure(st, index, id);
        own_start(st, ep, track, index, id);
        track->shows = true;
        track->answered = !is_host_ep(ep);
        if (is_host_ep(ep)) {
            track->host_ticks = 0;
            track->echo_ticks = 0;
            body_sync_authority_t auth;
            body_sync_authority(ep->sync, id, &auth);
            track->answer_number = auth.number;
            track->answered_on_host = true;
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_GRANTED);
        } else {
            track->awaiting = true;
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_PENDING);
        }
        return;
    }
    case BODY_SYNC_VERB_THROW:
    case BODY_SYNC_VERB_DROP: {
        if (!c->held) {
            finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
            return;
        }
        body_sync_id_t held = c->held;
        if (a->verb == BODY_SYNC_VERB_THROW) {
            target_point(st, ep, &a->target, point, &id);
            float from[3], rot[4], velocity[3];
            pose_of(ep, body_sync_id_slot(held), from, rot);
            const body_sync_character_tuning_t *t = &st->scene.character;
            if (c->held_heavy) {
                float speed = a->speed > 0.0f ? a->speed : t->heavy_throw_speed;
                if (!(speed >= t->heavy_throw_speed && speed <= t->heavy_throw_speed_max)) {
                    finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
                    return;
                }
                /* As the game: she turns to the point first and the body leaves her hands at
                   that facing, so a wide load never sweeps through her on the way out. */
                float her[3];
                stand_character_position(c, ep->world, her);
                float dx = point[0] - her[0], dz = point[2] - her[2];
                if (dx * dx + dz * dz > 1e-6f) {
                    c->yaw = atan2f(dx, dz);
                }
                stand_character_carry(c, ep->world);
                stand_heavy_throw(c->yaw, speed, t->heavy_throw_lift, velocity);
            } else {
                stand_ballistic(from, point, a->speed > 0.0f ? a->speed : t->throw_speed, velocity);
                float dx = point[0] - from[0], dz = point[2] - from[2];
                if (dx * dx + dz * dz > 1e-6f) {
                    c->yaw = atan2f(dx, dz);
                }
            }
            own_motion(st, ep, track, index, held, velocity);
            body_sync_set_holder(ep->sync, held, BODY_SYNC_ID_NONE);
            stand_character_release(c, ep->world, velocity);
            stand_character_threw(c);
        } else {
            body_sync_set_holder(ep->sync, held, BODY_SYNC_ID_NONE);
            stand_character_release(c, ep->world, NULL);
        }
        body_sync_claim(ep->sync, held, BODY_SYNC_HOLD_UNTIL_SETTLED);
        check_moves(st, ep);
        begin_measure(st, index, held);
        track->shows = true;
        finish_action(st, ep, index, BODY_SYNC_OUTCOME_DONE);
        return;
    }
    case BODY_SYNC_VERB_RECALL:
    case BODY_SYNC_VERB_REMOVE:
        host_rule(st, ep, index);
        return;
    }
}

static void punch_landed(body_sync_stand_t *st, endpoint_t *ep, int32_t index) {
    stand_character_t *c = player_character(st, ep, st->scenario.actions[index].player);
    body_sync_id_t target = stand_character_punch_target(c, ep->world);
    if (!target) {
        set_outcome(st, index, BODY_SYNC_OUTCOME_MISSED);
        return;
    }
    float origin[3];
    stand_character_position(c, ep->world, origin);
    begin_measure(st, index, target);
    action_track_t *track = track_of(st, index);
    if (is_host_ep(ep)) {
        stand_target_t t = target_of(st, ep, target);
        stand_effect_t effect;
        if (stand_rules_hit(&t, origin, st->scene.character.punch_range, &effect) && apply_effect(st, effect, target, origin) != APPLIED_REFUSED) {
            body_sync_cue_id_t cue;
            uint32_t tick = coop_session_tick(ep->session);
            if (cue_make(st, ep, tick, &cue)) {
                cue_relay(st, cue, tick, STAND_CUE_HIT, target);
            }
            set_outcome(st, index, BODY_SYNC_OUTCOME_HIT);
            if (track) {
                track->shows = true;
                track->host_ticks = 0;
                track->echo_ticks = 0;
                track->answered_on_host = true;
            }
        } else {
            set_outcome(st, index, BODY_SYNC_OUTCOME_REJECTED);
            if (track) {
                track->measuring = false;
            }
        }
        return;
    }
    /* The punch's cue plays here now and rides its claim; past the tick's cue cap the claim goes
       without one (cue 0). */
    stand_record_t r = {.type = STAND_REC_HIT, .target = target, .action = (uint16_t)index, .tick = coop_session_tick(ep->session)};
    memcpy(r.origin, origin, sizeof(r.origin));
    body_sync_cue_id_t cue;
    r.cue = cue_make(st, ep, r.tick, &cue) ? cue.sequence : 0;
    queue_record(st, ep, BODY_SYNC_SEAT_HOST, &r);
    if (track) {
        track->awaiting = true;
        track->shows = true;
        track->answered = true;
    }
}

static void act_player(body_sync_stand_t *st, endpoint_t *ep, uint8_t player, uint32_t tick) {
    stand_character_t *c = player_character(st, ep, player);
    if (!c || !c->present || !body_sync_is_local(ep->sync, stand_world_id(ep->world, c->slot))) {
        return;
    }
    int32_t previous = stand_schedule_active(&st->schedule, player);
    int32_t index = stand_schedule_next(&st->schedule, player, tick);
    if (index >= 0) {
        if (previous >= 0 && previous != index) {
            action_track_t *cut = track_of(st, previous);
            if (cut && !cut->ended) {
                cut->ended = true;
                if (cut->outcome == BODY_SYNC_OUTCOME_PENDING && !cut->awaiting) {
                    cut->outcome = BODY_SYNC_OUTCOME_FAILED;
                }
            }
            stand_character_stop(c, ep->world);
        }
        start_action(st, ep, index);
    }
}

static void act(body_sync_stand_t *st, endpoint_t *ep, uint32_t tick) {
    for (uint8_t p = 0; p < BODY_SYNC_ENDPOINTS_MAX; p++) {
        bool late = st->local && p != st->ref_walker;
        if (late && tick < st->ref_shift) {
            continue;
        }
        act_player(st, ep, p, late ? tick - st->ref_shift : tick);
    }
}

static void character_tick_player(body_sync_stand_t *st, endpoint_t *ep, uint8_t player) {
    stand_character_t *c = player_character(st, ep, player);
    if (!c || !c->present || !body_sync_is_local(ep->sync, stand_world_id(ep->world, c->slot))) {
        return;
    }
    stand_char_status_t status = stand_character_tick(c, ep->world);
    body_sync_id_t me = stand_world_id(ep->world, c->slot);
    uint8_t activity = (uint8_t)stand_character_activity(c);
    body_sync_set_data(ep->sync, me, &activity, 1);
    int32_t index = stand_schedule_active(&st->schedule, player);
    if (index < 0) {
        return;
    }
    const body_sync_action_t *a = &st->scenario.actions[index];
    if (status == STAND_CHAR_LANDED && a->verb == BODY_SYNC_VERB_PUNCH) {
        punch_landed(st, ep, index);
    } else if (status == STAND_CHAR_DONE) {
        action_track_t *track = track_of(st, index);
        finish_action(st, ep, index, a->verb == BODY_SYNC_VERB_PUNCH && track ? track->outcome : BODY_SYNC_OUTCOME_DONE);
    } else if (status == STAND_CHAR_FAILED) {
        finish_action(st, ep, index, BODY_SYNC_OUTCOME_FAILED);
    }
}

static void character_tick(body_sync_stand_t *st, endpoint_t *ep) {
    for (uint8_t p = 0; p < BODY_SYNC_ENDPOINTS_MAX; p++) {
        character_tick_player(st, ep, p);
    }
}

/* ---- host decisions ---- */

/* A catch: a grab of a body flying under another guest. The host's copy of that body runs a round
   trip and more ahead of what the catcher saw, so where the host shows the two now is no evidence;
   the seam's contact measure is: the catcher's character on the path the host's own taken states of
   it show, the body put back along its velocity to the claim's tick. The grab took it within
   `reach` of the character's centre, so at most reach less the capsule's radius from its box; the
   measure's slop for its own evidence (how far its path and the body's may have bent since) comes
   on top, not a touch's, which a grab needs none of. */
static bool catch_in_reach(const body_sync_stand_t *st, endpoint_t *host, const body_sync_claim_event_t *claim, const stand_target_t *t,
                           const body_sync_authority_t *now) {
    if (!t->live || !t->desc || t->character || t->held || !(t->desc->flags & BODY_SYNC_BODY_GRABBABLE) ||
        body_sync_id_slot(claim->id) >= STAND_BODIES_MAX || !stand_rules_in_throw_flight(&st->hands[body_sync_id_slot(claim->id)], now) ||
        claim->seat >= st->scene.player_count) {
        return false;
    }
    body_sync_id_t agent = stand_world_id(host->world, character_slot(st, claim->seat));
    body_sync_authority_t mine;
    if (!agent || !body_sync_authority(host->sync, agent, &mine) || mine.seat != claim->seat) {
        return false;
    }
    body_sync_contact_t c;
    if (body_sync_check_contact(host->sync, claim->seat, agent, mine.number, claim->id, claim->tick, &c) != BODY_SYNC_CONTACT_OK) {
        return false;
    }
    float grab = st->scene.character.reach - st->scene.character.radius;
    return c.gap <= c.reach - c.slop + grab;
}

static void answer_claims(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    body_sync_claim_event_t claim;
    while (body_sync_poll_claim(host->sync, &claim)) {
        stand_target_t t = target_of(st, host, claim.id);
        float claimant[3] = {0.0f, -1e6f, 0.0f};
        uint32_t slot = character_slot(st, claim.seat);
        if (claim.seat < st->scene.player_count && host->world->slots[slot].live) {
            stand_character_position(&(stand_character_t){.slot = slot}, host->world, claimant);
        }
        body_sync_authority_t now;
        body_sync_authority(host->sync, claim.id, &now);
        /* Only a throw of another guest's is caught (stand_rules_in_throw_flight): one she carries,
           pushes or was granted stays hers, so two catchers of one throw get it once and a caught
           body is not caught back until it is thrown again. */
        bool caught = now.seat != BODY_SYNC_SEAT_HOST && now.seat != claim.seat;
        bool granted = caught ? catch_in_reach(st, host, &claim, &t, &now) : stand_rules_grab(&t, claimant, st->scene.character.reach);
        int32_t grab = -1;
        for (uint32_t i = 0; i < st->scenario.action_count && grab < 0; i++) {
            const action_track_t *a = &st->actions[i];
            if (a->awaiting && !a->answered_on_host && a->ref_id == claim.id && st->scenario.actions[i].verb == BODY_SYNC_VERB_GRAB &&
                st->scenario.actions[i].player == claim.seat) {
                grab = (int32_t)i;
            }
        }
        /* The thrower's packets of the flight sent before she hears of the catch come in late. */
        if (granted && caught && grab >= 0) {
            open_late(st, grab, claim.id);
        }
        /* A catch puts the body in her hand on the host, whatever hold she claimed: a claim of a
           settled hold with no holder would leave it a flight another guest could catch from her. */
        bool as_grab = claim.hold == BODY_SYNC_HOLD_UNTIL_RELEASE;
        if (granted && caught) {
            body_sync_answer_as(host->sync, &claim, BODY_SYNC_HOLD_UNTIL_RELEASE);
        } else {
            body_sync_answer(host->sync, &claim, granted);
        }
        check_moves(st, host);
        body_sync_authority(host->sync, claim.id, &now);
        uint32_t body = body_sync_id_slot(claim.id);
        if (granted && body < STAND_BODIES_MAX) {
            st->hands[body] = (stand_hand_t){.known = as_grab, .seat = now.seat, .number = now.number};
        }
        if (grab >= 0) {
            action_track_t *a = &st->actions[grab];
            a->answered_on_host = true;
            a->answer_number = now.number;
            a->host_ticks = (int32_t)(st->now - a->start_tick);
            a->seen_mask |= 1u;
        }
    }
}

/* Where a knock by `agent` comes from on the host: the agent's pose there, or beside the target. */
static void impact_origin(endpoint_t *host, body_sync_id_t agent, const stand_target_t *t, float origin[3]) {
    float rot[4];
    if (stand_world_slot(host->world, agent)) {
        pose_of(host, body_sync_id_slot(agent), origin, rot);
        return;
    }
    memcpy(origin, t->position, sizeof(t->position));
    origin[0] -= 1.0f;
}

static bool apply_impact(body_sync_stand_t *st, stand_effect_t effect, body_sync_id_t agent, body_sync_id_t target, const stand_target_t *t) {
    float origin[3];
    impact_origin(&st->ep[0], agent, t, origin);
    return apply_effect(st, effect, target, origin) == APPLIED_DONE;
}

/* A guest's impact claim: once per key, through the seam's gate and the stand's limits, then the
   rule on the host's own target. The target's state dedupes across seats: a broken body is gone,
   a knocked one carries the flag, so a second seat's OK for the same contact applies nothing.
   A key enters its seat's ring before its verdict, so a refused claim is not judged again while
   the ring holds it; once the ring forgets it, a retry meets the same gate on what the host itself
   took of that body, which by then has aged past the claim's grace. */
static void judge_impact(body_sync_stand_t *st, uint8_t seat, const stand_record_t *r, const stand_target_t *t) {
    endpoint_t *host = &st->ep[0];
    if (!stand_claim_keys_add(&st->judged[seat], (stand_claim_key_t){.agent = r->body, .target = r->target, .number = r->number, .seat = seat})) {
        st->claims_repeat[seat]++;
        return;
    }
    body_sync_contact_t c;
    body_sync_contact_verdict_t verdict = body_sync_check_contact(host->sync, seat, r->body, r->number, r->target, r->tick, &c);
    if (verdict == BODY_SYNC_CONTACT_OK && c.ended) {
        st->claims_ended[seat]++;
    }
    if (verdict != BODY_SYNC_CONTACT_OK || !stand_impact_accepts(c.gap, c.reach, c.approach_max, r->speed)) {
        st->claims_rejected[seat]++;
        return;
    }
    if (r->cue != 0) {
        cue_relay(st, (body_sync_cue_id_t){.origin = seat, .sequence = r->cue}, r->tick, STAND_CUE_IMPACT, r->target);
    }
    if (apply_impact(st, stand_rules_impact(t, r->speed), r->body, r->target, t)) {
        st->claim_effects[seat]++;
    } else {
        st->claims_idle[seat]++;
    }
}

static void judge_hit(body_sync_stand_t *st, uint8_t seat, const stand_record_t *r, const stand_target_t *t) {
    endpoint_t *host = &st->ep[0];
    stand_effect_t effect;
    applied_t applied = stand_rules_hit(t, r->origin, st->scene.character.punch_range, &effect) ? apply_effect(st, effect, r->target, r->origin)
                                                                                                 : APPLIED_REFUSED;
    bool accepted = applied != APPLIED_REFUSED;
    if (accepted && r->cue != 0) {
        cue_relay(st, (body_sync_cue_id_t){.origin = seat, .sequence = r->cue}, r->tick, STAND_CUE_HIT, r->target);
    }
    stand_record_t verdict = {.type = STAND_REC_VERDICT, .target = r->target, .action = r->action, .accepted = accepted ? 1 : 0};
    if (seat < st->endpoints && st->ep[seat].active) {
        queue_record(st, host, seat, &verdict);
    }
    action_track_t *track = track_of(st, r->action);
    if (track && accepted) {
        track->answered_on_host = true;
    }
    if (applied == APPLIED_DONE) {
        st->claim_effects[seat]++;
    } else if (accepted) {
        st->claims_idle[seat]++;
    } else {
        st->claims_rejected[seat]++;
    }
}

static void answer_stand_claims(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    for (uint8_t seat = 1; seat < st->endpoints; seat++) {
        for (uint32_t i = 0; i < st->claim_count[seat]; i++) {
            const stand_record_t *r = &st->claims[seat][i].record;
            stand_target_t t = target_of(st, host, r->target);
            if (r->type == STAND_REC_HIT) {
                judge_hit(st, seat, r, &t);
            } else {
                judge_impact(st, seat, r, &t);
            }
        }
        st->claim_count[seat] = 0;
    }
}

/* The owner of a flying body judges its contacts with the host's own rule: the host applies its
   bodies' at once, a guest claims under the number its body flies with. A guest whose body names
   no number (a claim not yet granted) sends nothing: an effect missed, never a false one. */
static void impacts(body_sync_stand_t *st, endpoint_t *ep) {
    for (uint32_t i = 0; i < ep->world->hit_count; i++) {
        const stand_hit_t *h = &ep->world->hits[i];
        for (int side = 0; side < 2; side++) {
            uint32_t flying = side ? h->slot_b : h->slot_a;
            uint32_t other = side ? h->slot_a : h->slot_b;
            body_sync_id_t fid = stand_world_id(ep->world, flying);
            body_sync_id_t tid = stand_world_id(ep->world, other);
            body_sync_authority_t a;
            if (!fid || !tid || !body_sync_is_local(ep->sync, fid) || !body_sync_authority(ep->sync, fid, &a) ||
                a.hold != BODY_SYNC_HOLD_UNTIL_SETTLED) {
                continue;
            }
            stand_target_t t = target_of(st, ep, tid);
            stand_effect_t effect = stand_rules_impact(&t, h->speed);
            if (effect == STAND_EFFECT_NONE) {
                continue;
            }
            if (is_host_ep(ep)) {
                body_sync_cue_id_t cue;
                uint32_t tick = coop_session_tick(ep->session);
                if (cue_make(st, ep, tick, &cue)) {
                    cue_relay(st, cue, tick, STAND_CUE_IMPACT, tid);
                }
                apply_impact(st, effect, fid, tid, &t);
                continue;
            }
            uint16_t number = 0;
            if (!body_sync_contact_number(ep->sync, fid, &number)) {
                continue;
            }
            /* Marked sent only once queued: a claim the full queue dropped goes again at the next hit,
               and its cue plays only with a claim that goes. */
            stand_claim_key_t key = {.agent = fid, .target = tid, .number = number, .seat = ep->index};
            stand_record_t r = {.type = STAND_REC_IMPACT, .target = tid, .body = fid, .number = number, .speed = h->speed,
                                .tick = coop_session_tick(ep->session)};
            body_sync_cue_id_t cue;
            if (!stand_claim_keys_has(&ep->claimed, key) && queue_room(ep, BODY_SYNC_SEAT_HOST)) {
                r.cue = cue_make(st, ep, r.tick, &cue) ? cue.sequence : 0;
                queue_record(st, ep, BODY_SYNC_SEAT_HOST, &r);
                stand_claim_keys_add(&ep->claimed, key);
            }
        }
    }
}

/* ---- network ---- */

static uint8_t left_reason_of(uint32_t code) {
    switch (code) {
    case COOP_CLOSE_LEFT:
        return BODY_SYNC_LEFT_LEFT;
    case COOP_CLOSE_HOST_LEFT:
        return BODY_SYNC_LEFT_HOST_LEFT;
    case NET_LINK_REASON_TIMEOUT:
    case COOP_CLOSE_TIMEOUT:
        return BODY_SYNC_LEFT_TIMEOUT;
    case COOP_CLOSE_STALLED:
        return BODY_SYNC_LEFT_STALLED;
    case COOP_CLOSE_KICKED:
    case COOP_CLOSE_FORMAT:
        return BODY_SYNC_LEFT_KICKED;
    default:
        return code >= COOP_CLOSE_GAME_FIRST && code <= COOP_CLOSE_GAME_LAST ? BODY_SYNC_LEFT_KICKED : BODY_SYNC_LEFT_OTHER;
    }
}

static void mark_left(body_sync_stand_t *st, uint8_t seat, uint32_t code) {
    if (seat < BODY_SYNC_ENDPOINTS_MAX && !st->left[seat]) {
        st->left[seat] = true;
        st->left_tick[seat] = st->now;
        st->left_reason[seat] = left_reason_of(code);
    }
}

/* A session that ended answers nothing more: what its player waits for ends (a grab refused, a
   hit rejected) and what she is doing stops, so the run never waits on a world that is gone. */
static void end_pending(body_sync_stand_t *st, uint8_t player) {
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        action_track_t *a = &st->actions[i];
        if (a->started && a->awaiting && st->scenario.actions[i].player == player) {
            a->awaiting = false;
            a->measuring = false;
            a->outcome = st->scenario.actions[i].verb == BODY_SYNC_VERB_GRAB ? BODY_SYNC_OUTCOME_REFUSED : BODY_SYNC_OUTCOME_REJECTED;
        }
    }
    int32_t active = stand_schedule_active(&st->schedule, player);
    if (active >= 0) {
        action_track_t *a = &st->actions[active];
        if (!a->ended) {
            a->ended = true;
            a->outcome = a->outcome == BODY_SYNC_OUTCOME_PENDING ? BODY_SYNC_OUTCOME_FAILED : a->outcome;
        }
        stand_schedule_end(&st->schedule, player);
    }
}

/* Its own leave: the session closes (the host hears LEFT), the link goes, and its world and seam
   stay as they were for the checks until a join replaces them. */
static void guest_leave(body_sync_stand_t *st, uint8_t g) {
    endpoint_t *ep = &st->ep[g];
    bool was = ep->active;
    coop_session_destroy(ep->session);
    ep->session = NULL;
    if (ep->link) {
        net_link_destroy(ep->link);
        ep->link = NULL;
    }
    ep->active = false;
    ep->joining = false;
    ep->awaiting_table = false;
    mark_left(st, g, COOP_CLOSE_LEFT);
    end_pending(st, g);
    if (was) {
        stand_metrics_closed(&st->metrics, g, st->now, COOP_CLOSE_LEFT, coop_close_name(COOP_CLOSE_LEFT));
    }
}

/* The host's leave ends the session for every guest (HOST_LEFT); its link stays open to linger. */
static void host_leave(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    bool was = host->active;
    coop_session_destroy(host->session);
    host->session = NULL;
    host->active = false;
    mark_left(st, BODY_SYNC_ENDPOINT_HOST, COOP_CLOSE_HOST_LEFT);
    end_pending(st, BODY_SYNC_ENDPOINT_HOST);
    if (was) {
        stand_metrics_closed(&st->metrics, BODY_SYNC_ENDPOINT_HOST, st->now, COOP_CLOSE_HOST_LEFT, coop_close_name(COOP_CLOSE_HOST_LEFT));
    }
}

/* The stand's rule for a player who left: what its character carried falls where it is. */
static void drop_carried_of(body_sync_stand_t *st, uint8_t seat) {
    endpoint_t *host = &st->ep[0];
    body_sync_id_t carrier = stand_world_id(host->world, character_slot(st, seat));
    for (uint32_t slot = 0; carrier && slot < STAND_BODIES_MAX; slot++) {
        body_sync_id_t id = stand_world_id(host->world, slot);
        body_sync_authority_t a;
        if (id && body_sync_authority(host->sync, id, &a) && a.holder == carrier && body_sync_is_local(host->sync, id)) {
            body_sync_set_holder(host->sync, id, BODY_SYNC_ID_NONE);
            body_sync_release(host->sync, id);
            /* The seam's let-go set its type; it falls from rest: the carry's velocity was its
               carrier's, and no throw let it go. */
            b3BodyId body = host->world->slots[slot].body;
            b3Body_SetLinearVelocity(body, (b3Vec3){0.0f, 0.0f, 0.0f});
            b3Body_SetAngularVelocity(body, (b3Vec3){0.0f, 0.0f, 0.0f});
            stand_world_set_held(host->world, slot, false, 0);
        }
    }
}

static void close_peer(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat) {
    if (is_host_ep(ep)) {
        coop_session_kick(ep->session, seat, COOP_CLOSE_GAME_FIRST);
    } else {
        ep->active = false;
        mark_left(st, ep->index, COOP_CLOSE_FORMAT);
        end_pending(st, ep->index);
        stand_metrics_closed(&st->metrics, ep->index, st->now, COOP_CLOSE_FORMAT, coop_close_name(COOP_CLOSE_FORMAT));
    }
}

static void stand_record_in(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat, const stand_record_t *r) {
    if (is_host_ep(ep)) {
        if (seat == BODY_SYNC_SEAT_HOST || seat >= BODY_SYNC_ENDPOINTS_MAX) {
            return;
        }
        /* A claim's cue id is its id: a copy of one taken is a repeat and is not judged again, and
           one past the seat's cue cap for its tick is refused with it. A cue stamped far from the
           host's picture of its seat is refused with its claim, before it could be relayed or
           stand as that seat's newest on the host. A claim without a cue (0) rests on the lane's
           once-in-order alone. */
        body_sync_cue_verdict_t v =
            r->cue == 0 ? BODY_SYNC_CUE_PLAY : cue_take(st, ep, seat, (body_sync_cue_id_t){.origin = seat, .sequence = r->cue}, r->tick);
        if (v == BODY_SYNC_CUE_REFUSED || v == BODY_SYNC_CUE_FAR) {
            if (v == BODY_SYNC_CUE_FAR) {
                ep->kept.cue_implausible++;
                st->cue_implausible[seat]++;
            } else {
                ep->kept.cue_refused++;
            }
            st->claims_format[seat]++;
            return;
        }
        st->claims_in[seat]++;
        if (v == BODY_SYNC_CUE_OWN || v == BODY_SYNC_CUE_SEEN) {
            ep->kept.cue_seen++;
            st->claims_repeat[seat]++;
            return;
        }
        pending_claim_t pending = {.seat = seat, .record = *r};
        if (v == BODY_SYNC_CUE_CAPPED) {
            st->cue_capped[seat]++;
            pending.record.cue = 0; /* judged as an intent without a cue: nothing relayed */
        }
        if (st->claim_count[seat] < SEAT_CLAIMS_MAX) {
            st->claims[seat][st->claim_count[seat]++] = pending;
        } else {
            st->claims_overflow[seat]++;
        }
        return;
    }
    switch (r->type) {
    case STAND_REC_VERDICT: {
        action_track_t *track = track_of(st, r->action);
        if (track && track->awaiting && st->scenario.actions[r->action].player == ep->index) {
            track->awaiting = false;
            track->outcome = r->accepted ? BODY_SYNC_OUTCOME_HIT : BODY_SYNC_OUTCOME_REJECTED;
            /* The echo is the answer showing on the actor, whether the delays are still watched. */
            track->echo_ticks = (int32_t)(st->now - track->start_tick);
            if (!r->accepted) {
                track->measuring = false;
            }
        }
        break;
    }
    case STAND_REC_SPAWN: {
        uint32_t slot = body_sync_id_slot(r->target);
        if (r->source >= st->scene.template_count ||
            !stand_world_spawn(ep->world, r->target, &st->scene.templates[r->source], r->position, r->rotation, r->velocity, r->angular)) {
            ep->kept.claim_stale++;
            break;
        }
        body_sync_bind_t bind = {.body = ep->world->slots[slot].body, .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
        body_sync_bind(ep->sync, r->target, &bind);
        if (ep->spawn_id[slot] != r->target) {
            ep->spawn_id[slot] = r->target;
            ep->spawn_count[slot] = 0;
        }
        ep->spawn_count[slot]++;
        break;
    }
    case STAND_REC_CUE: {
        body_sync_cue_id_t id = {.origin = r->cue_origin, .sequence = r->cue};
        switch (cue_take(st, ep, seat, id, r->tick)) {
        case BODY_SYNC_CUE_PLAY:
            cue_hold(st, ep, id, r->tick);
            break;
        case BODY_SYNC_CUE_OWN:
            ep->kept.cue_echoes++;
            break;
        case BODY_SYNC_CUE_SEEN:
            ep->kept.cue_seen++;
            break;
        case BODY_SYNC_CUE_REFUSED:
        case BODY_SYNC_CUE_CAPPED: /* the host's verdict alone: a guest never caps */
            ep->kept.cue_refused++;
            break;
        case BODY_SYNC_CUE_FAR:
            ep->kept.cue_implausible++;
            break;
        }
        break;
    }
    case STAND_REC_REMOVE:
        drop_if_held(ep, r->target);
        body_sync_unbind(ep->sync, r->target);
        stand_world_remove(ep->world, r->target);
        break;
    default:
        break;
    }
}

/* A stand record's bytes after the family byte. A guest sends only claims: one the parser
   refuses is counted and dropped, it costs that claim and not the seat. A host's record that
   does not parse leaves the guest's world unknowable: false, and the session closes. */
static bool stand_bytes_in(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat, uint32_t stamp, const uint8_t *data, uint32_t size) {
    stand_record_t r;
    char why[96];
    if (!stand_record_decode(data, size, seat == BODY_SYNC_SEAT_HOST, stamp, &st->limits, &r, why, sizeof(why))) {
        if (is_host_ep(ep) && seat < BODY_SYNC_ENDPOINTS_MAX) {
            st->claims_format[seat]++;
            return true;
        }
        return false;
    }
    ep->kept.records_in[r.type]++;
    stand_record_in(st, ep, seat, &r);
    return true;
}

/* ---- `send`: opaque records ---- */

static uint8_t blob_byte(uint32_t i, uint32_t index, uint32_t sender) { return (uint8_t)(i * 167u + index * 31u + sender * 7u + 11u); }

/* The family byte, the action's index and the sender, then bytes the receiver can check one by one. */
static void blob_write(uint8_t *out, uint32_t size, uint32_t index, uint8_t sender) {
    out[0] = STAND_FAMILY_BLOB;
    out[1] = (uint8_t)index;
    out[2] = (uint8_t)(index >> 8);
    out[3] = sender;
    for (uint32_t i = 4; i < size; i++) {
        out[i] = blob_byte(i, index, sender);
    }
}

/* Handed to every session it goes to now, or refused as the session refuses it. */
static body_sync_outcome_t blob_send(body_sync_stand_t *st, endpoint_t *ep, int32_t index) {
    const body_sync_action_t *a = &st->scenario.actions[index];
    blob_write(st->blob, a->send_bytes, (uint32_t)index, ep->index);
    bool any = false, failed = false;
    for (uint8_t seat = 0; seat < st->endpoints; seat++) {
        if (seat == ep->index || (!is_host_ep(ep) && seat != BODY_SYNC_SEAT_HOST) || !coop_session_seated(ep->session, seat)) {
            continue;
        }
        coop_send_result_t r = coop_session_send_record(ep->session, seat, st->blob, a->send_bytes);
        if (r == COOP_SEND_TOO_LARGE) {
            return BODY_SYNC_OUTCOME_REFUSED; /* one size for every seat: the first refuses for all */
        }
        if (r != COOP_SEND_OK) {
            failed = true;
            continue;
        }
        any = true;
        st->blob_due[index] |= (uint8_t)(1u << seat);
        st->blob_session[index][seat] = st->sessions[seat];
    }
    return any && !failed ? BODY_SYNC_OUTCOME_DONE : BODY_SYNC_OUTCOME_FAILED;
}

/* Untrusted bytes: anything but a `send` of this sender, whole and byte for byte, is refused. */
static bool blob_in(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat, const uint8_t *data, uint32_t size) {
    if (size < 4) {
        return false;
    }
    uint32_t index = (uint32_t)data[1] | ((uint32_t)data[2] << 8);
    uint8_t sender = data[3];
    if (index >= st->scenario.action_count) {
        return false;
    }
    const body_sync_action_t *a = &st->scenario.actions[index];
    if (a->verb != BODY_SYNC_VERB_SEND || a->player != sender || size != a->send_bytes || sender != (is_host_ep(ep) ? seat : BODY_SYNC_SEAT_HOST)) {
        return false;
    }
    for (uint32_t i = 4; i < size; i++) {
        if (data[i] != blob_byte(i, index, sender)) {
            return false;
        }
    }
    uint8_t *got = &st->blob_got[index][ep->index];
    *got = *got < 255 ? (uint8_t)(*got + 1u) : *got;
    return true;
}

static bool record_in(body_sync_stand_t *st, endpoint_t *ep, uint8_t seat, uint32_t tick, const uint8_t *data, uint32_t size) {
    if (size < 1) {
        return false;
    }
    switch (data[0]) {
    case STAND_FAMILY_SEAM:
        return body_sync_receive_record(ep->sync, seat, tick, data + 1, size - 1) != BODY_SYNC_FORMAT;
    case STAND_FAMILY_STAND:
        return stand_bytes_in(st, ep, seat, tick, data + 1, size - 1);
    case STAND_FAMILY_BLOB:
        return blob_in(st, ep, seat, data, size);
    default:
        return false;
    }
}

/* ---- a late joiner's table: the seam's (body_sync_table_write, body_sync_table_apply) ---- */

static uint8_t table_source(void *context, body_sync_id_t id) {
    const body_sync_stand_t *st = context;
    uint32_t slot = body_sync_id_slot(id);
    return slot < STAND_BODIES_MAX && st->spawn_source_id[slot] == id ? st->spawn_source[slot] : (uint8_t)BODY_SYNC_TABLE_SCENE;
}

static uint32_t table_write(body_sync_stand_t *st, uint8_t seat) {
    return body_sync_table_write(st->ep[0].sync, table_source, st, st->table, sizeof(st->table), st->table_why[seat], sizeof(st->table_why[seat]));
}

typedef struct table_join {
    body_sync_stand_t *st;
    endpoint_t *ep;
} table_join_t;

static body_sync_id_t join_scene_id(void *context, uint32_t slot) {
    const stand_world_t *w = ((table_join_t *)context)->ep->world;
    const stand_slot_t *s = &w->slots[slot];
    return slot < w->base && s->live && s->desc.motion != BODY_SYNC_MOTION_STATIC ? stand_world_id(w, slot) : BODY_SYNC_ID_NONE;
}

static b3BodyId join_spawn(void *context, const body_sync_table_entry_t *e) {
    table_join_t *j = context;
    uint32_t slot = body_sync_id_slot(e->id);
    if (!stand_world_spawn(j->ep->world, e->id, &j->st->scene.templates[e->source], e->position, e->rotation, e->velocity, e->angular)) {
        return b3_nullBodyId;
    }
    j->ep->spawn_id[slot] = e->id;
    j->ep->spawn_count[slot] = 1;
    return j->ep->world->slots[slot].body;
}

static void join_remove(void *context, body_sync_id_t id) {
    table_join_t *j = context;
    uint32_t slot = body_sync_id_slot(id);
    if (slot < STAND_BODIES_MAX && j->ep->spawn_id[slot] == id) {
        j->ep->spawn_id[slot] = 0;
        j->ep->spawn_count[slot] = 0;
    }
    stand_world_remove(j->ep->world, id);
}

static bool join_bind(void *context, body_sync_id_t id, b3BodyId *body, body_sync_class_t *body_class) {
    const stand_slot_t *s = stand_world_slot(((table_join_t *)context)->ep->world, id);
    if (!s) {
        return false;
    }
    *body = s->body;
    *body_class = s->character ? BODY_SYNC_CLASS_CHARACTER : (s->desc.flags & BODY_SYNC_BODY_HEAVY) ? BODY_SYNC_CLASS_HEAVY : BODY_SYNC_CLASS_LIGHT;
    return true;
}

/* The joiner's world as the seam's table apply sees it: the scene's bounds and the stand's speed
   limits, scene bodies below the world's spawn base and the scene's templates above it. */
static bool table_apply(body_sync_stand_t *st, endpoint_t *ep, const uint8_t *data, uint32_t size) {
    table_join_t join = {.st = st, .ep = ep};
    body_sync_table_world_t world = {
        .context = &join,
        .slots = STAND_BODIES_MAX,
        .spawn_base = ep->world->base,
        .template_count = st->scene.template_count,
        .scene_id = join_scene_id,
        .spawn = join_spawn,
        .remove = join_remove,
        .bind = join_bind,
    };
    if (!body_sync_table_apply(ep->sync, data, size, &world, st->table_why[ep->index], sizeof(st->table_why[ep->index]))) {
        return false;
    }
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        body_sync_id_t id = stand_world_id(ep->world, slot);
        body_sync_authority_t a;
        /* Held as the host has it, not as the table says: a table that lost the hold is caught. */
        ep->join_watch[slot] = id && body_sync_authority(st->ep[0].sync, id, &a) && a.holder != BODY_SYNC_ID_NONE &&
                               b3Body_IsValid(body_sync_body(ep->sync, id)) && !body_sync_is_local(ep->sync, id);
        if (ep->join_watch[slot]) {
            float q[4];
            drawn_pose(ep, slot, ep->join_from[slot], q);
        }
    }
    stand_character_init(&ep->character, ep->world, ep->index);
    return true;
}

/* The host's answer to a seat that joins after the start: her character back under her seat
   (the leave gave it to the host), then the table as a coop baseline. */
static void host_greet(body_sync_stand_t *st, uint8_t seat) {
    endpoint_t *host = &st->ep[0];
    body_sync_id_t character = stand_world_id(host->world, character_slot(st, seat));
    body_sync_authority_t a;
    if (character && body_sync_authority(host->sync, character, &a) && a.seat != seat) {
        body_sync_assign(host->sync, character, seat, BODY_SYNC_HOLD_UNTIL_RELEASE);
        check_moves(st, host);
    }
    uint32_t size = seat < BODY_SYNC_ENDPOINTS_MAX ? table_write(st, seat) : 0;
    if (size == 0 && seat < BODY_SYNC_ENDPOINTS_MAX) {
        stand_metrics_closed(&st->metrics, seat, st->now, COOP_CLOSE_GAME_FIRST, st->table_why[seat]);
    }
    if (size == 0 || coop_session_send_baseline(host->session, seat, st->table, size) != COOP_SEND_OK) {
        coop_session_kick(host->session, seat, COOP_CLOSE_GAME_FIRST);
    }
}

/* The table is in: the host's records from here on follow it. */
static void table_taken(body_sync_stand_t *st, endpoint_t *ep) {
    ep->awaiting_table = false;
    ep->built = true;
    st->left[ep->index] = false;
}

static void rest_motion(const endpoint_t *ep, uint32_t slot, float *speed, float *spin);

static void note_cut_flight(body_sync_stand_t *st, uint8_t g) {
    endpoint_t *ep = &st->ep[g];
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX && ep->built; slot++) {
        const stand_slot_t *s = &ep->world->slots[slot];
        body_sync_id_t id = stand_world_id(ep->world, slot);
        body_sync_authority_t a;
        float speed = 0.0f, spin;
        st->cut_flight[g][slot] = false;
        if (s->live && !s->character && s->desc.motion != BODY_SYNC_MOTION_STATIC && body_sync_authority(ep->sync, id, &a) &&
            body_sync_is_local(ep->sync, id) && a.holder == BODY_SYNC_ID_NONE) {
            rest_motion(ep, slot, &speed, &spin);
            st->cut_flight[g][slot] = speed >= REST_SPEED;
        }
    }
}

/* A guest's link identity in the stand is its sim place's: 100 + its index. */
static bool guest_of_identity(uint64_t identity, uint8_t *g) {
    if (identity < 100u + 1u || identity >= 100u + BODY_SYNC_ENDPOINTS_MAX) {
        return false;
    }
    *g = (uint8_t)(identity - 100u);
    return true;
}

static void note_seat_joined(body_sync_stand_t *st, uint64_t identity, uint8_t seat) {
    uint8_t g;
    if (!guest_of_identity(identity, &g)) {
        return;
    }
    if (seat < BODY_SYNC_ENDPOINTS_MAX && seat != g) {
        st->seat_taken_by[seat] = g; /* the stand numbers a guest's seat and endpoint alike */
    }
    if (st->seat_first[g] == 0) {
        st->seat_first[g] = (uint8_t)(seat + 1u);
    } else {
        st->seat_returns[g]++;
        st->seat_moved[g] = st->seat_moved[g] || st->seat_first[g] != seat + 1u;
    }
    st->orphan_gone[g] = false;
}

/* Taken before the seam hands the seat's bodies back: what she owned is what must be the host's. */
static void note_seat_left(body_sync_stand_t *st, endpoint_t *host, uint8_t seat, bool kept, uint32_t reason) {
    if (kept) {
        st->seat_kept_left[seat] = true;
        st->seat_kept_reason[seat] = left_reason_of(reason);
    } else {
        st->seat_unkept_left[seat] = true;
    }
    st->orphan_gone[seat] = true;
    st->orphan_owned[seat] = 0;
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        const stand_slot_t *s = &host->world->slots[slot];
        body_sync_authority_t a;
        st->orphan_slot[seat][slot] = false;
        if (s->live && !s->character && s->desc.motion != BODY_SYNC_MOTION_STATIC &&
            body_sync_authority(host->sync, stand_world_id(host->world, slot), &a) && a.seat == seat) {
            st->orphan_slot[seat][slot] = true;
            st->orphan_owned[seat]++;
            b3Vec3 at = b3Body_GetPosition(s->body);
            st->orphan_pose[seat][slot][0] = at.x;
            st->orphan_pose[seat][slot][1] = at.y;
            st->orphan_pose[seat][slot][2] = at.z;
        }
    }
}

static void poll_events(body_sync_stand_t *st, endpoint_t *ep) {
    coop_event_t ev;
    while (ep->active && coop_session_poll(ep->session, &ev)) {
        switch (ev.type) {
        case COOP_EVENT_WELCOME:
            if (ep->late && coop_session_seat(ep->session) != ep->index) {
                guest_leave(st, ep->index); /* the stand's players keep their seats */
                break;
            }
            body_sync_seat_joined(ep->sync, BODY_SYNC_SEAT_HOST);
            for (uint8_t seat = 0; seat < BODY_SYNC_ENDPOINTS_MAX; seat++) {
                cue_seat_reset(st, ep, seat);
            }
            break;
        case COOP_EVENT_SEAT_JOINED:
            cue_seat_reset(st, ep, ev.seat);
            if (is_host_ep(ep)) {
                note_seat_joined(st, ev.identity, ev.seat);
                body_sync_seat_joined(ep->sync, ev.seat);
                if (ev.seat < BODY_SYNC_ENDPOINTS_MAX) {
                    st->seated[ev.seat] = true;
                    if (st->started) {
                        host_greet(st, ev.seat);
                    }
                }
            }
            break;
        case COOP_EVENT_SEAT_LEFT:
            cue_seat_reset(st, ep, ev.seat);
            if (is_host_ep(ep) && ev.seat < BODY_SYNC_ENDPOINTS_MAX) {
                st->claim_count[ev.seat] = 0; /* its unjudged claims' ids count anew if it comes back */
                st->seated[ev.seat] = false;
                ep->queues[ev.seat].head = ep->queues[ev.seat].count = 0; /* the old session's, never the next one's */
                note_seat_left(st, ep, ev.seat, ev.kept, ev.reason);
                body_sync_seat_left(ep->sync, ev.seat);
                drop_carried_of(st, ev.seat);
                mark_left(st, ev.seat, ev.reason);
                stand_metrics_closed(&st->metrics, ev.seat, st->now, ev.reason, coop_close_name(ev.reason));
            }
            break;
        case COOP_EVENT_CLOSED:
            ep->active = false;
            ep->awaiting_table = false;
            mark_left(st, ep->index, ev.reason);
            end_pending(st, ep->index);
            stand_metrics_closed(&st->metrics, ep->index, st->now, ev.reason, coop_close_name(ev.reason));
            break;
        case COOP_EVENT_STATE:
            if (ep->awaiting_table) {
                break; /* states of a world this side does not hold yet */
            }
            if (body_sync_receive_state(ep->sync, ev.seat, ev.tick, ev.data, ev.size) == BODY_SYNC_FORMAT) {
                close_peer(st, ep, ev.seat);
            }
            break;
        case COOP_EVENT_RECORD:
            if (ep->awaiting_table) {
                break; /* sent before the table was cut: inside it */
            }
            if (!record_in(st, ep, ev.seat, ev.tick, ev.data, ev.size)) {
                close_peer(st, ep, ev.seat);
            }
            break;
        case COOP_EVENT_BASELINE:
            /* Only a late joiner waits for one, and a table it cannot take leaves it nothing to play. */
            if (!ep->awaiting_table || !table_apply(st, ep, ev.data, ev.size)) {
                if (ep->awaiting_table) {
                    stand_metrics_closed(&st->metrics, ep->index, st->now, COOP_CLOSE_LEFT, st->table_why[ep->index]);
                }
                guest_leave(st, ep->index);
                break;
            }
            table_taken(st, ep);
            break;
        }
    }
}

static int guest_of(const endpoint_t *ep, uint8_t seat) { return is_host_ep(ep) ? (int)seat - 1 : (int)ep->index - 1; }

/* The pace of this endpoint's state packets to each seat follows its session's stats; the
   budget at full pace is the seam's packet, the floor what keeps its staleness bound. */
static void pace_look(body_sync_stand_t *st, endpoint_t *ep, uint32_t cap_state) {
    if (!ep->paced) {
        uint32_t floor = body_sync_state_budget_min(ep->sync);
        coop_pace_config_t pc = {.tick_hz = BODY_SYNC_TICK_HZ, .budget_max = cap_state, .budget_min = floor < cap_state ? floor : cap_state};
        ep->paced = coop_pace_init(&ep->pace, &pc);
    }
    coop_session_stats_t stats;
    coop_session_stats(ep->session, &stats);
    if (ep->paced) {
        coop_pace_update(&ep->pace, &stats, net_link_sim_time(st->sim));
    }
    for (uint8_t seat = 1; is_host_ep(ep) && seat < st->endpoints && seat <= BODY_SYNC_GUESTS_MAX; seat++) {
        if (stats.path[seat] && stats.seats[seat].state_flooded > st->metrics.state_flooded[seat - 1u]) {
            st->metrics.state_flooded[seat - 1u] = stats.seats[seat].state_flooded;
        }
    }
}

static void send_all(body_sync_stand_t *st, endpoint_t *ep) {
    uint32_t cap_state = coop_session_state_max(ep->session);
    uint32_t cap_record = coop_session_record_max(ep->session);
    cap_state = cap_state > PACKET_MAX ? PACKET_MAX : cap_state;
    cap_record = cap_record > PACKET_MAX ? PACKET_MAX : cap_record;
    pace_look(st, ep, cap_state);
    const bool pacing = ep->paced;
    const uint32_t tick = coop_session_tick(ep->session);
    for (uint8_t seat = 0; seat < st->endpoints; seat++) {
        if (seat == ep->index || (!is_host_ep(ep) && seat != BODY_SYNC_SEAT_HOST) || !coop_session_seated(ep->session, seat)) {
            continue;
        }
        int guest = guest_of(ep, seat);
        int direction = is_host_ep(ep) ? STAND_DIR_TO_GUEST : STAND_DIR_TO_HOST;
        uint32_t size = 0, flushed = 0;
        const bool due = !pacing || coop_pace_due(&ep->pace, seat, tick);
        /* Below full pace the budget is the tick's bytes to the seat, all packets together; a
           seam that writes several packets a tick goes on from its cursor next due tick, so every body takes its turn and the bytes a second fall with the budget. */
        const uint32_t budget = pacing ? coop_pace_budget(&ep->pace, seat) : cap_state;
        const bool limited = budget < cap_state;
        const uint32_t floor = body_sync_state_budget_min(ep->sync);
        uint32_t left = limited ? budget : UINT32_MAX;
        bool tried_state = false, sent_state = false;
        while (due && left >= floor && body_sync_write_state(ep->sync, seat, st->packet, left < cap_state ? left : cap_state, &size)) {
            uint32_t number = 0;
            flushed += size;
            if (limited) {
                left -= size;
            }
            tried_state = true;
            if (coop_session_send_state(ep->session, seat, st->packet, size, &number) == COOP_SEND_OK) {
                body_sync_state_sent(ep->sync, seat, number);
                sent_state = true;
            }
            /* A flooding guest: the same packet again and again, as fast as its link takes. */
            for (uint32_t n = 0; !is_host_ep(ep) && st->now < ep->kept.flood_until && n < FLOOD_PER_TICK; n++) {
                (void)coop_session_send_state(ep->session, seat, st->packet, size, NULL);
            }
        }
        if (tried_state && is_host_ep(ep) && guest >= 0) {
            stand_metrics_state_tick(&st->metrics, (uint32_t)guest, st->now, sent_state);
        }
        uint32_t numbers[64];
        uint32_t n = body_sync_unresolved(ep->sync, seat, numbers, 64);
        for (uint32_t i = 0; i < n; i++) {
            coop_packet_fate_t fate = coop_session_packet_fate(ep->session, seat, numbers[i]);
            if (fate != COOP_PACKET_PENDING) {
                body_sync_resolve(ep->sync, seat, numbers[i], fate == COOP_PACKET_ARRIVED);
            }
        }
        bool seam_left = false;
        while (cap_record > 1 && body_sync_peek_record(ep->sync, seat, st->packet + 1, cap_record - 1, &size)) {
            st->packet[0] = STAND_FAMILY_SEAM;
            if (coop_session_send_record(ep->session, seat, st->packet, size + 1) != COOP_SEND_OK) {
                seam_left = true;
                break;
            }
            body_sync_pop_record(ep->sync, seat);
            flushed += size + 1;
            if (guest >= 0) {
                stand_metrics_bytes(&st->metrics, (uint32_t)guest, direction, BODY_SYNC_TRAFFIC_AUTHORITY, 1, st->now);
            }
        }
        /* The stand's records wait behind the seam's: a claim must not overtake the release or
           take it follows, even when it alone would fit. */
        out_queue_t *q = &ep->queues[seat];
        while (!seam_left && q->count > 0) {
            if (coop_session_send_record(ep->session, seat, q->data[q->head], q->size[q->head]) != COOP_SEND_OK) {
                break;
            }
            flushed += q->size[q->head];
            if (guest >= 0) {
                stand_metrics_bytes(&st->metrics, (uint32_t)guest, direction, BODY_SYNC_SEAM_KINDS + q->kind[q->head], q->size[q->head], st->now);
            }
            q->head = (q->head + 1) % QUEUE_MAX;
            q->count--;
        }
        if (guest >= 0 && flushed > cap_state) {
            st->flush_over[guest]++;
        }
    }
    coop_session_set_idle_ticks(ep->session, pacing ? coop_pace_idle_ticks(&ep->pace) : 1U);
}

/* ---- one endpoint tick ---- */

static void after_apply(body_sync_stand_t *st, endpoint_t *ep) {
    stand_world_t *w = ep->world;
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *s = &w->slots[slot];
        if (!s->live || s->character || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
            continue;
        }
        body_sync_authority_t a;
        body_sync_id_t id = stand_world_id(w, slot);
        if (body_sync_authority(ep->sync, id, &a)) {
            /* The seam keeps the character bits on a copy that meets this side's characters. */
            bool light_copy = !body_sync_is_local(ep->sync, id) && !(s->desc.flags & BODY_SYNC_BODY_HEAVY) &&
                              !body_sync_meets_characters(ep->sync, id);
            stand_world_set_held(w, slot, a.holder != BODY_SYNC_ID_NONE, light_copy ? (uint64_t)STAND_CAT_CHARACTER : 0u);
        }
        if ((body_sync_flags(ep->sync, stand_world_id(w, slot)) & KNOCK_FLAG) != 0) {
            s->knocked = true;
        }
        float rot[4];
        pose_of(ep, slot, ep->tracks[slot].applied, rot);
        ep->tracks[slot].applied_copy = !body_sync_is_local(ep->sync, id);
    }
    stand_character_t *c = &ep->character;
    if (c->held && !body_sync_is_local(ep->sync, c->held)) {
        c->held = BODY_SYNC_ID_NONE;
        c->held_heavy = false;
    }
    (void)st;
}

/* The poses this endpoint simulated this tick, after its step, under the session tick k its
   state packets carry: the units of the copies' playback ticks. */
static void record_owner(endpoint_t *ep, uint32_t k) {
    ep->ring_any = true;
    ep->ring_newest = k;
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *s = &ep->world->slots[slot];
        if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
            continue;
        }
        body_sync_id_t id = stand_world_id(ep->world, slot);
        owner_ring_t *r = &ep->rings[slot];
        if (r->id != id) {
            memset(r, 0, sizeof(*r));
            r->id = id;
        }
        if (!body_sync_is_local(ep->sync, id)) {
            continue;
        }
        float rot[4];
        pose_of(ep, slot, r->position[k % RING_TICKS], rot);
        r->tag[k % RING_TICKS] = k + 1u;
    }
}

static bool owner_at(const owner_ring_t *r, double played, float out[3]);
static bool moving_at(const owner_ring_t *r, double played);


/* What this endpoint draws of every body after its step, under the session tick k. */
static void record_drawn(const body_sync_stand_t *st, endpoint_t *ep, uint32_t k) {
    (void)st;
    if (!ep->drawn_rings || !ep->drawn_turns) {
        return;
    }
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *s = &ep->world->slots[slot];
        if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
            continue;
        }
        body_sync_id_t id = stand_world_id(ep->world, slot);
        owner_ring_t *r = &ep->drawn_rings[slot];
        if (r->id != id) {
            memset(r, 0, sizeof(*r));
            r->id = id;
        }
        float rot[4], *at = r->position[k % RING_TICKS];
        drawn_pose(ep, slot, at, rot);
        memcpy(ep->drawn_turns[(size_t)slot * RING_TICKS + k % RING_TICKS], rot, sizeof(rot));
        r->tag[k % RING_TICKS] = k + 1u;
    }
}

/* The own actions of the players this endpoint simulates, not yet shown. */
static bool own_pending(const body_sync_stand_t *st, const endpoint_t *ep, uint32_t i) {
    const action_track_t *a = &st->actions[i];
    return !st->local && a->started && a->own && a->own_ticks < 0 && st->scenario.actions[i].player == ep->index;
}

static void own_before_step(body_sync_stand_t *st, endpoint_t *ep) {
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        const stand_character_t *c = player_character(st, ep, st->scenario.actions[i].player);
        if (own_pending(st, ep, i) && st->scenario.actions[i].verb == BODY_SYNC_VERB_GRAB && c) {
            stand_character_hold_point(c, ep->world, st->actions[i].own_hold);
        }
    }
}

/* A body that moves only as it is set: kinematic, or every axis locked (a copy the rest hold pins). */
static bool moves_by_placement(b3BodyId body) {
    b3MotionLocks l = b3Body_GetMotionLocks(body);
    return b3Body_GetType(body) == b3_kinematicBody || (l.linearX && l.linearY && l.linearZ && l.angularX && l.angularY && l.angularZ);
}

static float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* A walk's or a throw's drawn move over tick k shows it when it goes at least half the action's own
   step along that step, and lies nearer that step than the move made before the input: an input
   that has not acted leaves the subject on its old motion (a walk running on, a body carried).
   Box3D moves a free body its set velocity times a tick (gravity adds 2.7 mm). A walk takes the
   floor plane only. */
static bool own_moved(const endpoint_t *ep, const body_sync_action_t *act, const action_track_t *a, uint32_t k) {
    float now[3], before[3], m[3], off_step[3], off_prior[3], step[3];
    const owner_ring_t *r = &ep->drawn_rings[body_sync_id_slot(a->own_id)];
    if (!drawn_at(r, a->own_id, k, now)) {
        return false;
    }
    if (k == a->own_acted_k) {
        memcpy(before, a->own_from, sizeof(before));
    } else if (k == 0u || !drawn_at(r, a->own_id, k - 1u, before)) {
        return false;
    }
    bool floor = act->verb == BODY_SYNC_VERB_WALK;
    for (int i = 0; i < 3; i++) {
        bool keep = !floor || i != 1;
        m[i] = keep ? now[i] - before[i] : 0.0f;
        step[i] = keep ? a->own_step[i] : 0.0f;
        off_step[i] = m[i] - step[i];
        off_prior[i] = m[i] - (keep ? a->own_prior[i] : 0.0f);
    }
    float length = sqrtf(dot3(step, step));
    return length > 0.0f && dot3(m, step) / length >= 0.5f * length && dot3(off_step, off_step) <= dot3(off_prior, off_prior);
}

/* The grabbed body simulated here in this character's hand, the character carrying, and drawn at
   the hold point the carry set before the step: a kinematic body the step leaves where it was put,
   so within float noise (1 mm) and the render offset the seam glides out of a body that was a copy
   (local_correction leaves that offset to the seam's law). */
static bool own_held(const endpoint_t *ep, const stand_character_t *c, const action_track_t *a) {
    body_sync_authority_t auth;
    float at[3], rot[4], offset[3] = {0.0f, 0.0f, 0.0f}, turn[4];
    if (!body_sync_is_local(ep->sync, a->own_id) || !body_sync_authority(ep->sync, a->own_id, &auth) ||
        auth.holder != stand_world_id(ep->world, c->slot) || stand_character_activity(c) != BODY_SYNC_ACTIVITY_CARRY) {
        return false;
    }
    drawn_pose(ep, body_sync_id_slot(a->own_id), at, rot);
    body_sync_render_offset(ep->sync, a->own_id, offset, turn);
    return stand_distance3(at, a->own_hold) <= 0.001f + sqrtf(dot3(offset, offset));
}

static void own_after_step(body_sync_stand_t *st, endpoint_t *ep, uint32_t k) {
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        if (!own_pending(st, ep, i)) {
            continue;
        }
        action_track_t *a = &st->actions[i];
        const body_sync_action_t *act = &st->scenario.actions[i];
        const stand_character_t *c = player_character(st, ep, act->player);
        if (!c || !stand_world_slot(ep->world, a->own_id)) {
            continue;
        }
        if (act->verb == BODY_SYNC_VERB_WALK || act->verb == BODY_SYNC_VERB_THROW) {
            /* A dated input's ticks before it acted are read back from the drawn ring. */
            for (; a->own_next_k <= k && a->own_ticks < 0; a->own_next_k++) {
                if (own_moved(ep, act, a, a->own_next_k)) {
                    a->own_ticks = (int32_t)(a->own_next_k - a->own_k);
                }
            }
            /* A walk done unmoved had nowhere to go; one that failed unmoved was stopped. */
            if (a->own_ticks < 0 && act->verb == BODY_SYNC_VERB_WALK && a->ended && a->outcome == BODY_SYNC_OUTCOME_DONE) {
                a->own = false;
            }
            continue;
        }
        bool shown = act->verb == BODY_SYNC_VERB_GRAB ? own_held(ep, c, a) : stand_character_activity(c) == BODY_SYNC_ACTIVITY_PUNCH;
        if (shown) {
            a->own_ticks = (int32_t)(k - a->own_k);
        }
    }
}

static void endpoint_tick(body_sync_stand_t *st, endpoint_t *ep) {
    uint32_t k = ep->ticks_run;
    coop_session_set_time(ep->session, net_link_sim_time(st->sim));
    if (st->now >= ep->kept.deaf_until) {
        poll_events(st, ep);
    }
    if (!ep->active) {
        return;
    }
    /* The seam counts in the tick its state packets carry, so a claim's tick, a local body's
       playback tick and a copy's owner tick share one unit with the owner rings. */
    uint32_t seam_tick = coop_session_tick(ep->session);
    body_sync_apply(ep->sync, seam_tick);
    check_moves(st, ep);
    cue_release_due(st, ep);
    after_apply(st, ep);
    act(st, ep, k);
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *s = &ep->world->slots[slot];
        if (s->live && !s->character && s->desc.motion != BODY_SYNC_MOTION_STATIC) {
            pose_of(ep, slot, ep->tracks[slot].acted, ep->tracks[slot].acted_rot);
        }
    }
    if (is_host_ep(ep)) {
        answer_claims(st);
        answer_stand_claims(st);
        stand_world_walk_routes(ep->world, ep->sync);
    }
    character_tick(st, ep);
    own_before_step(st, ep);
    stand_world_step(ep->world);
    fire_contacts(st, ep);
    record_owner(ep, coop_session_tick(ep->session)); /* the tick its state packets carry */
    record_drawn(st, ep, coop_session_tick(ep->session));
    own_after_step(st, ep, coop_session_tick(ep->session));
    impacts(st, ep);
    body_sync_collect(ep->sync, seam_tick);
    send_all(st, ep);
    coop_session_end_tick(ep->session);
    ep->ticks_run++;
}

/* ---- network items ---- */

static uint32_t due(const endpoint_t *ep, uint32_t stand_ticks);

static void apply_conditions(body_sync_stand_t *st, uint8_t guest) {
    endpoint_t *ep = &st->ep[guest];
    if (!ep->link) {
        return;
    }
    for (int dir = 0; dir < 2; dir++) {
        net_link_conditions_t c = st->conditions[guest][dir];
        if (st->rough) {
            c.delay_ms = fmaxf(c.delay_ms, ROUGH_DELAY_MS);
            c.loss = fmaxf(c.loss, ROUGH_SHARE);
            c.reorder = fmaxf(c.reorder, ROUGH_SHARE);
            c.reorder_ms = fmaxf(c.reorder_ms, ROUGH_REORDER_MS);
        }
        net_link_sim_set_conditions(st->sim, ep->link, dir == 0 ? NET_LINK_SIM_TO_HOST : NET_LINK_SIM_TO_GUEST, &c);
    }
}

static void endpoint_free(endpoint_t *ep);

static void traffic_add(body_sync_traffic_t *to, const body_sync_traffic_t *t) {
    for (uint32_t k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        to->sent_bytes[k] += t->sent_bytes[k];
        to->received_bytes[k] += t->received_bytes[k];
    }
    to->packets_sent += t->packets_sent;
    to->records_sent += t->records_sent;
    to->stale += t->stale;
    to->rejected += t->rejected;
    to->refused += t->refused;
    to->deferred += t->deferred;
    to->stale_max_ticks = t->stale_max_ticks > to->stale_max_ticks ? t->stale_max_ticks : to->stale_max_ticks;
    to->claim_timeouts += t->claim_timeouts;
}

/* A guest's seam traffic toward the host over the run: its earlier sessions' and this one's. */
static void guest_seam_traffic(const endpoint_t *ep, body_sync_traffic_t *out) {
    *out = ep->kept.seam_before;
    body_sync_traffic_t now;
    if (ep->sync && body_sync_traffic(ep->sync, BODY_SYNC_SEAT_HOST, &now)) {
        traffic_add(out, &now);
    }
}

static body_sync_config_t seam_config(const body_sync_stand_t *st, b3WorldId world, uint8_t seat) {
    body_sync_config_t sc = {.world = world,
                             .seat = seat,
                             .seats = st->endpoints,
                             .tick_hz = BODY_SYNC_TICK_HZ,
                             .max_speed = st->limits.max_speed,
                             .max_spin = st->limits.max_spin,
                             .character_category = STAND_CAT_CHARACTER};
    memcpy(sc.bounds_min, st->limits.bounds_min, sizeof(sc.bounds_min));
    memcpy(sc.bounds_max, st->limits.bounds_max, sizeof(sc.bounds_max));
    return sc;
}

static bool endpoint_build(body_sync_stand_t *st, endpoint_t *ep, bool bind, body_sync_error_t *error);
static coop_session_t *guest_session(body_sync_stand_t *st, endpoint_t *ep, uint32_t tick);

/* Its old link's place frees once the host has polled its leave: until then the join waits. */
static void try_join(body_sync_stand_t *st, uint8_t g) {
    endpoint_t *ep = &st->ep[g];
    if (!ep->active && ep->link) {
        /* Its session closed (a timeout, a stall): the old connection gives its place back. */
        coop_session_destroy(ep->session);
        ep->session = NULL;
        net_link_destroy(ep->link);
        ep->link = NULL;
    }
    net_link_t *link = net_link_sim_guest(st->sim, 100u + g);
    if (!link) {
        return;
    }
    if (st->capture) {
        net_link_capture_attach(link, st->capture, g);
    }
    uint32_t join_tick = ep->join_tick;
    body_sync_traffic_t before;
    if (ep->sync && body_sync_traffic(ep->sync, BODY_SYNC_SEAT_HOST, &before)) {
        traffic_add(&ep->kept.seam_before, &before);
    }
    memset(st->seam_prev[g - 1u][1], 0, sizeof(st->seam_prev[g - 1u][1])); /* the new seam counts from zero */
    endpoint_kept_t kept = ep->kept;
    endpoint_free(ep);
    memset(ep, 0, sizeof(*ep));
    ep->index = g;
    ep->join_tick = join_tick;
    ep->kept = kept;
    body_sync_error_t error;
    if (!endpoint_build(st, ep, false, &error)) {
        net_link_destroy(link);
        return; /* out of memory: it stays away */
    }
    ep->link = link;
    apply_conditions(st, g);
    if (st->cut_until[g] != 0) {
        net_link_sim_set_cut(st->sim, link, true);
    }
    ep->ticks_run = due(ep, st->now);
    ep->session = guest_session(st, ep, st->start_tick[g] + ep->ticks_run);
    if (!ep->session) {
        /* Out of memory: it stays away. */
        net_link_destroy(ep->link);
        ep->link = NULL;
        return;
    }
    ep->active = true;
    ep->late = true;
    ep->awaiting_table = true;
    st->sessions[g]++;
}

static void fire_net(body_sync_stand_t *st, const body_sync_net_event_t *e) {
    if (st->local || e->endpoint >= st->endpoints) {
        return;
    }
    if (e->kind != BODY_SYNC_NET_CONDITIONS && e->kind != BODY_SYNC_NET_FLOOD && e->duration_ticks > st->frozen_max) {
        st->frozen_max = e->duration_ticks;
    }
    switch (e->kind) {
    case BODY_SYNC_NET_CONDITIONS:
        for (int dir = 0; dir < 2; dir++) {
            if (!(e->directions & (dir == 0 ? BODY_SYNC_TO_HOST : BODY_SYNC_TO_GUEST))) {
                continue;
            }
            net_link_conditions_t *c = &st->conditions[e->endpoint][dir];
            if (e->fields & BODY_SYNC_FIELD_DELAY) c->delay_ms = e->conditions.delay_ms;
            if (e->fields & BODY_SYNC_FIELD_JITTER) c->jitter_ms = e->conditions.jitter_ms;
            if (e->fields & BODY_SYNC_FIELD_LOSS) c->loss = e->conditions.loss;
            if (e->fields & BODY_SYNC_FIELD_DUPLICATE) c->duplicate = e->conditions.duplicate;
            if (e->fields & BODY_SYNC_FIELD_REORDER) c->reorder = e->conditions.reorder;
            if (e->fields & BODY_SYNC_FIELD_REORDER_DELAY) c->reorder_ms = e->conditions.reorder_ms;
            if (e->fields & BODY_SYNC_FIELD_RATE) c->rate_bytes_per_s = e->conditions.rate_bytes_per_s;
            float way = c->delay_ms + c->jitter_ms + (c->reorder > 0.0f ? c->reorder_ms : 0.0f);
            st->one_way_max_ms = way > st->one_way_max_ms ? way : st->one_way_max_ms;
        }
        apply_conditions(st, e->endpoint);
        break;
    case BODY_SYNC_NET_CUT:
        if (st->ep[e->endpoint].link) {
            net_link_sim_set_cut(st->sim, st->ep[e->endpoint].link, true);
            st->cut_until[e->endpoint] = e->tick + e->duration_ticks;
            note_cut_flight(st, e->endpoint);
        }
        break;
    case BODY_SYNC_NET_STALL:
        st->ep[e->endpoint].kept.stall_until = e->tick + e->duration_ticks;
        break;
    case BODY_SYNC_NET_DEAF:
        st->ep[e->endpoint].kept.deaf_until = e->tick + e->duration_ticks;
        break;
    case BODY_SYNC_NET_FLOOD:
        st->ep[e->endpoint].kept.flood_until = e->tick + e->duration_ticks;
        break;
    case BODY_SYNC_NET_LEAVE:
        if (e->endpoint == BODY_SYNC_ENDPOINT_HOST) {
            host_leave(st);
        } else {
            guest_leave(st, e->endpoint);
        }
        break;
    case BODY_SYNC_NET_JOIN:
        st->ep[e->endpoint].joining = true;
        st->ep[e->endpoint].join_tick = e->tick;
        break;
    }
}

/* ---- sampling ---- */

static bool moved(const float a[3], const float b[3], float by) { return stand_distance3(a, b) >= by; }

static void track_actions(body_sync_stand_t *st) {
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        action_track_t *a = &st->actions[i];
        const body_sync_action_t *act_desc = &st->scenario.actions[i];
        uint8_t actor = act_desc->player;
        if (!a->started) {
            continue;
        }
        endpoint_t *actor_ep = &st->ep[actor];
        /* A guest's grab is answered by the host's assignment as the actor's seam sees it. */
        if (a->awaiting && act_desc->verb == BODY_SYNC_VERB_GRAB && actor_ep->active) {
            body_sync_authority_t auth;
            if (!body_sync_authority(actor_ep->sync, a->ref_id, &auth)) {
                a->awaiting = false;
                a->outcome = BODY_SYNC_OUTCOME_REFUSED;
            } else if (auth.seat == actor) {
                a->awaiting = false;
                a->outcome = BODY_SYNC_OUTCOME_GRANTED;
                a->echo_ticks = (int32_t)(st->now - a->start_tick);
            } else if (!body_sync_is_local(actor_ep->sync, a->ref_id)) {
                a->awaiting = false;
                a->outcome = BODY_SYNC_OUTCOME_REFUSED;
                a->echo_ticks = (int32_t)(st->now - a->start_tick);
                /* The seam's claim limit ends a claim in the apply that turns it back into a copy,
                   so a timeout counted by now is this refusal's. */
                body_sync_traffic_t t;
                if (body_sync_traffic(actor_ep->sync, BODY_SYNC_SEAT_HOST, &t) && t.claim_timeouts > actor_ep->timeouts_matched) {
                    actor_ep->timeouts_matched++;
                    a->timed_out = true;
                }
            }
        }
        if (!a->measuring) {
            continue;
        }
        if (!a->ref_set) {
            for (uint32_t e = 0; e < st->endpoints; e++) {
                stand_slot_t *s = st->ep[e].built ? stand_world_slot(st->ep[e].world, a->ref_id) : NULL;
                if (s) {
                    float rot[4];
                    drawn_pose(&st->ep[e], body_sync_id_slot(a->ref_id), a->ref_pos[e], rot);
                }
            }
            a->ref_set = true;
            continue;
        }
        int32_t elapsed = (int32_t)(st->now - a->start_tick);
        /* A walk counts for the delays only once its own character has moved. */
        if (act_desc->verb == BODY_SYNC_VERB_WALK && !a->shows && actor_ep->built && stand_world_slot(actor_ep->world, a->ref_id)) {
            float at[3], rot[4];
            drawn_pose(actor_ep, body_sync_id_slot(a->ref_id), at, rot);
            a->shows = moved(at, a->ref_pos[actor], MOVED_M);
        }
        uint8_t all = 0;
        for (uint32_t e = 0; e < st->endpoints; e++) {
            if (e != actor && st->ep[e].active) {
                all |= (uint8_t)(1u << e);
            }
        }
        for (uint32_t e = 0; e < st->endpoints; e++) {
            endpoint_t *ep = &st->ep[e];
            if (e == actor || !ep->active || (a->seen_mask & (1u << e))) {
                continue;
            }
            bool shown = false;
            stand_slot_t *s = stand_world_slot(ep->world, a->ref_id);
            switch (act_desc->verb) {
            case BODY_SYNC_VERB_WALK:
            case BODY_SYNC_VERB_THROW:
            case BODY_SYNC_VERB_DROP:
                if (s) {
                    float at[3], rot[4];
                    drawn_pose(ep, body_sync_id_slot(a->ref_id), at, rot);
                    shown = moved(at, a->ref_pos[e], MOVED_M);
                }
                break;
            case BODY_SYNC_VERB_GRAB:
            case BODY_SYNC_VERB_RECALL: {
                body_sync_authority_t auth;
                shown = a->answered_on_host && body_sync_authority(ep->sync, a->ref_id, &auth) &&
                        (int16_t)(uint16_t)(auth.number - a->answer_number) >= 0;
                break;
            }
            case BODY_SYNC_VERB_REMOVE:
                shown = !s;
                break;
            case BODY_SYNC_VERB_PUNCH:
                if (a->outcome == BODY_SYNC_OUTCOME_HIT || is_host_ep(ep)) {
                    if (!s) {
                        shown = true;
                    } else if (s->knocked || (body_sync_flags(ep->sync, a->ref_id) & KNOCK_FLAG)) {
                        shown = true;
                    } else {
                        float at[3], rot[4];
                        drawn_pose(ep, body_sync_id_slot(a->ref_id), at, rot);
                        shown = moved(at, a->ref_pos[e], MOVED_M);
                    }
                }
                break;
            case BODY_SYNC_VERB_WAIT:
            case BODY_SYNC_VERB_SEND:
                break;
            }
            if (shown) {
                a->seen_mask |= (uint8_t)(1u << e);
                if (e == BODY_SYNC_ENDPOINT_HOST && a->host_ticks < 0) {
                    a->host_ticks = elapsed;
                }
            }
        }
        if ((a->seen_mask & all) == all && all != 0) {
            a->seen_ticks = elapsed;
            a->measuring = false;
        } else if (all == 0) {
            a->measuring = false;
        }
        if (elapsed > 10 * BODY_SYNC_TICK_HZ) {
            a->measuring = false;
        }
    }
}

static float delta_length(const float a[3], const float b[3]) { return stand_distance3(a, b); }

static bool ring_at(const owner_ring_t *r, int64_t k, float out[3]) {
    if (k < 0 || r->tag[(uint64_t)k % RING_TICKS] != (uint32_t)k + 1u) {
        return false;
    }
    memcpy(out, r->position[(uint64_t)k % RING_TICKS], sizeof(float) * 3);
    return true;
}

/* The owner's position at owner tick `played`, between its two ticks. */
static bool owner_at(const owner_ring_t *r, double played, float out[3]) {
    double base = floor(played);
    float a[3], b[3];
    if (!ring_at(r, (int64_t)base, a)) {
        return false;
    }
    float f = (float)(played - base);
    if (f <= 0.0f) {
        memcpy(out, a, sizeof(a));
        return true;
    }
    if (!ring_at(r, (int64_t)base + 1, b)) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        out[i] = a[i] + (b[i] - a[i]) * f;
    }
    return true;
}

static double segment_distance(const float p[3], const float a[3], const float b[3]) {
    double ab[3], ap[3], dot = 0.0, len = 0.0;
    for (int i = 0; i < 3; i++) {
        ab[i] = (double)b[i] - (double)a[i];
        ap[i] = (double)p[i] - (double)a[i];
        dot += ab[i] * ap[i];
        len += ab[i] * ab[i];
    }
    double u = len > 0.0 ? dot / len : 0.0;
    u = u < 0.0 ? 0.0 : u > 1.0 ? 1.0 : u;
    double d = 0.0;
    for (int i = 0; i < 3; i++) {
        double e = ap[i] - ab[i] * u;
        d += e * e;
    }
    return sqrt(d);
}

/* The distance from `at` to the owner's path over [played - PATH_TICKS, played + PATH_TICKS]. */
static double path_error(const owner_ring_t *r, double played, const float at[3]) {
    int64_t mid = (int64_t)floor(played);
    double best = (double)INFINITY;
    float prev[3], cur[3];
    bool have = false;
    for (int64_t k = mid - PATH_TICKS; k <= mid + PATH_TICKS; k++) {
        if (!ring_at(r, k, cur)) {
            have = false;
            continue;
        }
        double d = have ? segment_distance(at, prev, cur) : segment_distance(at, cur, cur);
        best = d < best ? d : best;
        memcpy(prev, cur, sizeof(cur));
        have = true;
    }
    return best;
}

/* The owner's move over owner ticks [from, to]. Across a tick where the owner itself jumped
   (a grab sets a body in the hands) the interpolated move understates it: the move is then
   that of the whole ticks around the interval, so a copy that shows the owner's own jump at
   another fraction of a tick is not counted as one. */
static double owner_move(const owner_ring_t *r, double from, double to, const float a[3], const float b[3]) {
    double d = (double)stand_distance3(a, b);
    int64_t k0 = (int64_t)floor(from), k1 = (int64_t)ceil(to);
    float first[3], prev[3], cur[3];
    bool have = false, jumped = false;
    for (int64_t k = k0; k <= k1; k++) {
        if (!ring_at(r, k, cur)) {
            continue;
        }
        if (!have) {
            memcpy(first, cur, sizeof(cur));
        }
        jumped = jumped || (have && stand_distance3(prev, cur) > OWNER_JUMP_M);
        memcpy(prev, cur, sizeof(cur));
        have = true;
    }
    double whole = have ? (double)stand_distance3(first, prev) : 0.0;
    return jumped && whole > d ? whole : d;
}

/* Every body's speeds this tick, for a driven body's rest (stand_drive_t). */
static void note_drives(body_sync_stand_t *st) {
    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built || !ep->active) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            const stand_slot_t *s = &ep->world->slots[slot];
            if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
                continue;
            }
            body_sync_id_t id = stand_world_id(ep->world, slot);
            if (ep->drive_id[slot] != id) {
                memset(&ep->drives[slot], 0, sizeof(ep->drives[slot]));
                ep->drive_id[slot] = id;
                ep->drive_seen[slot] = false;
            }
            /* A driven copy at rest moves by placements, which carry no velocity: its speed is its
               move since the last tick's note. */
            float at[7];
            pose_of(ep, slot, at, at + 3);
            bool driven = moves_by_placement(s->body);
            float moved = 0.0f, turned = 0.0f;
            if (driven && ep->drive_seen[slot]) {
                moved = stand_distance3(at, ep->drive_at[slot]) / STAND_DT;
                float d = fabsf(at[3] * ep->drive_at[slot][3] + at[4] * ep->drive_at[slot][4] + at[5] * ep->drive_at[slot][5] + at[6] * ep->drive_at[slot][6]);
                turned = 2.0f * acosf(d >= 1.0f ? 1.0f : d) / STAND_DT;
            }
            memcpy(ep->drive_at[slot], at, sizeof(at));
            ep->drive_seen[slot] = true;
            bool awake = b3Body_IsAwake(s->body);
            b3Vec3 w = b3Body_GetAngularVelocity(s->body);
            float speed = awake ? stand_world_speed(ep->world, slot) : 0.0f, spin = awake ? sqrtf(w.x * w.x + w.y * w.y + w.z * w.z) : 0.0f;
            stand_drive_note(&ep->drives[slot], driven ? fmaxf(speed, moved) : speed, driven ? fmaxf(spin, turned) : spin);
        }
    }
}

/* What a body moves at for the rest measures: a driven body's over its window (stand_drive_motion),
   awake or not, since a kinematic or pinned copy steps on the copy grid; else nothing asleep, or its
   velocities. */
static void rest_motion(const endpoint_t *ep, uint32_t slot, float *speed, float *spin) {
    const stand_slot_t *s = &ep->world->slots[slot];
    if (moves_by_placement(s->body)) {
        /* Placed asleep (a pinned copy sleeps with its island, and a transform set keeps it so),
           it moves all the same: its placements count before the sleep does. */
        stand_drive_motion(&ep->drives[slot], STAND_DT, speed, spin);
    } else if (!b3Body_IsAwake(s->body)) {
        *speed = *spin = 0.0f;
    } else {
        b3Vec3 w = b3Body_GetAngularVelocity(s->body);
        *speed = stand_world_speed(ep->world, slot);
        *spin = sqrtf(w.x * w.x + w.y * w.y + w.z * w.z);
    }
}

/* Whether a drawn ring holds a moving body at owner tick `played`: it moved by more than a pose's
   float noise over the tick before. At rest the pictures agree by the rest records; counting them
   would only dilute the quantiles. */
static bool moving_at(const owner_ring_t *r, double played) {
    float a[3], b[3];
    return owner_at(r, played, a) && owner_at(r, played - 1.0, b) && (double)stand_distance3(a, b) > REST_MOVE_M;
}

static void note_lost_takes(body_sync_stand_t *st) {
    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *ep = &st->ep[g];
        if (!ep->built || !ep->active) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            uint32_t count = 0;
            float hand_back = 0.0f;
            body_sync_id_t id = ep->world->slots[slot].live ? stand_world_id(ep->world, slot) : BODY_SYNC_ID_NONE;
            if (id) {
                (void)body_sync_lost_take(ep->sync, id, &count, &hand_back);
            }
            for (uint32_t k = ep->lost_seen[slot]; k < count; k++) {
                stand_metrics_lost_take(&st->metrics, g - 1u, (double)hand_back);
            }
            ep->lost_seen[slot] = count;
        }
    }
}

/* The lag-aligned gap: a copy E plays (on a guest the host's bodies, on the host a guest's),
   predicted or not, against what its owner O drew at the owner tick E shows; its physics stays
   within 2 m of that pose and a tick of the owner's travel (README, the lag-aligned gap) and its
   render offset adds at most SYNC_OFFSET_SNAP_M. Bodies relayed between
   guests play on a clock the stand cannot map back and are left out. A predicted copy in its pause
   is this guest's own answer to its touch, drawn ahead of the tick it plays, so it leaves the gap
   and is reported only. The prediction gap: a pause that began with its owner at rest, against
   the host's picture when the host shows that guest's moment (its playback of the guest's
   character reaches the guest's tick); both simulate one contact from one rest pose, so past it
   they differ by chaos. A pause begun on a moving owner shares no such moment: the flight-pause
   gap measures it at the playback tick, its lead included. */
/* Host: every body a guest's character carries, against that character's hold point as the host
   shows both. The guest sets the body there each tick before its step, so they part by one
   tick of the walk and the copy grid. */
/* A late joiner's copy of a body held at the join stays where the table put it until its owner's
   states play: bound held and kinematic, it neither falls nor drifts on before them. */
static void sample_join(body_sync_stand_t *st) {
    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *ep = &st->ep[g];
        for (uint32_t slot = 0; ep->active && ep->built && slot < STAND_BODIES_MAX; slot++) {
            if (!ep->join_watch[slot]) {
                continue;
            }
            body_sync_id_t id = stand_world_id(ep->world, slot);
            double owner_tick;
            if (!id || !b3Body_IsValid(body_sync_body(ep->sync, id)) || body_sync_playback(ep->sync, id, &owner_tick)) {
                ep->join_watch[slot] = false;
                continue;
            }
            float p[3], q[4];
            drawn_pose(ep, slot, p, q);
            stand_metrics_join_drift(&st->metrics, g - 1u, (double)stand_distance3(p, ep->join_from[slot]));
        }
    }
}

static void sample_carry(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    const body_sync_character_tuning_t *t = &st->scene.character;
    for (uint32_t g = 1; g < st->endpoints; g++) {
        uint32_t c = character_slot(st, g);
        body_sync_id_t character = stand_world_id(host->world, c);
        if (!st->ep[g].active || !character || !host->world->slots[c].live) {
            continue;
        }
        float at[3], rot[4];
        pose_of(host, c, at, rot);
        /* The facing yaw of (0, 0, 1) turned by the character's rotation. */
        const float yaw = atan2f(2.0f * (rot[0] * rot[2] + rot[3] * rot[1]), 1.0f - 2.0f * (rot[0] * rot[0] + rot[1] * rot[1]));
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            body_sync_id_t id = stand_world_id(host->world, slot);
            body_sync_authority_t a;
            if (slot == c || !host->world->slots[slot].live || !id || !body_sync_authority(host->sync, id, &a) || a.holder != character) {
                continue;
            }
            float p[3], q[4], hold[3];
            pose_of(host, slot, p, q);
            stand_hold_point(t, &host->world->slots[slot].desc, at, yaw, hold);
            stand_metrics_carry(&st->metrics, g - 1u, (double)stand_distance3(p, hold));
        }
    }
}

static void sample_aligned(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *guest = &st->ep[g];
        if (!guest->built || !guest->active) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            for (int side = 0; side < 2; side++) {
                endpoint_t *e = side ? guest : host, *o = side ? host : guest;
                stand_slot_t *s = &e->world->slots[slot];
                body_sync_id_t id = stand_world_id(e->world, slot);
                body_sync_authority_t a;
                double played = 0.0;
                if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC || body_sync_is_local(e->sync, id) || !body_sync_authority(e->sync, id, &a) ||
                    a.seat != o->index || !body_sync_playback(e->sync, id, &played)) {
                    continue;
                }
                const owner_ring_t *r = &o->drawn_rings[slot];
                float drawn[3], rot[4], truth[3];
                if (r->id != id || !owner_at(r, played, truth) || !moving_at(r, played)) {
                    continue;
                }
                /* A lost take's glide is the loser's picture handed back to the winner's, measured
                   at the hand-back (lost_takes); the copy itself is what is compared meanwhile. */
                uint32_t lost_count;
                float hand_back;
                if (body_sync_lost_take(e->sync, id, &lost_count, &hand_back)) {
                    pose_of(e, slot, drawn, rot);
                } else {
                    drawn_pose(e, slot, drawn, rot);
                }
                stand_metrics_aligned(&st->metrics, g - 1u, (double)stand_distance3(drawn, truth));
            }
        }
    }
}

/* A body a guest simulates: the seam's move of it at the apply or at a claim (a take-over's
   placement), measured once the tick's actions are done and before the game moves what it holds,
   plus what
   its render offset did beyond the seam's own decay, replayed on last tick's offset. Measured from
   the tick it turns local, against its pose and offset of the tick before (a copy's then): a
   take-over that keeps the drawn pose reads 0. An offset left from its time as a copy only
   decays, the copy's correction ending; once the seam sets one while the guest simulates the
   body, every change of it counts, the decay too (what the guest sees glide). */
static void sample_local(body_sync_stand_t *st) {
    for (uint32_t e = 1; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built || !ep->active) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            copy_track_t *t = &ep->tracks[slot];
            stand_slot_t *s = &ep->world->slots[slot];
            body_sync_id_t id = stand_world_id(ep->world, slot);
            /* after_apply skips characters: the seam never moves one it simulates. */
            if (!s->live || s->character || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
                t->local_valid = false;
                continue;
            }
            bool local = body_sync_is_local(ep->sync, id);
            float here[3], rot[4], offset[3] = {0.0f, 0.0f, 0.0f}, turn[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            pose_of(ep, slot, here, rot);
            if (!body_sync_render_offset(ep->sync, id, offset, turn)) {
                offset[0] = offset[1] = offset[2] = 0.0f;
                turn[0] = turn[1] = turn[2] = 0.0f;
                turn[3] = 1.0f;
            }
            bool continues = t->local_valid && t->local_id == id && ep->ticks_run == t->local_ticks_at + 1u && !t->applied_copy;
            t->local_own_offset = continues && t->local_now && t->local_own_offset;
            if (local && continues) {
                sync_offset_t law = {.position = {t->local_offset[0], t->local_offset[1], t->local_offset[2]},
                                     .rotation = {t->local_offset_rot[0], t->local_offset_rot[1], t->local_offset_rot[2], t->local_offset_rot[3]}};
                sync_offset_decay(&law, STAND_DT);
                float r[3], c[3];
                /* An offset gone to nothing is no offset the seam set: a take that bakes the drawn
                   pose into the body moves the body by what the offset held, which r takes back. */
                bool none_left = offset[0] == 0.0f && offset[1] == 0.0f && offset[2] == 0.0f && turn[3] == 1.0f;
                for (int i = 0; i < 3; i++) {
                    r[i] = offset[i] - law.position[i];
                    t->local_own_offset = t->local_own_offset || (!none_left && fabsf(r[i]) > 1e-5f);
                }
                for (int i = 0; i < 4; i++) {
                    t->local_own_offset = t->local_own_offset || (!none_left && fabsf(turn[i] - law.rotation[i]) > 1e-5f);
                }
                for (int i = 0; i < 3; i++) {
                    c[i] = t->acted[i] - t->local_stepped[i] + (t->local_own_offset ? offset[i] - t->local_offset[i] : r[i]);
                }
                /* The turn likewise: the offset's turn beyond the law (or every change of one the seam
                   set), after the seam's turn at the apply; drawn = offset turn * physics turn. */
                const float *expected = t->local_own_offset ? t->local_offset_rot : law.rotation;
                float back[4] = {-expected[0], -expected[1], -expected[2], expected[3]}, unturn[4] = {-t->local_stepped_rot[0], -t->local_stepped_rot[1], -t->local_stepped_rot[2], t->local_stepped_rot[3]};
                float by_offset[4], by_seam[4], both[4];
                const float none[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                stand_quat_mul(turn, back, by_offset);
                stand_quat_mul(t->acted_rot, unturn, by_seam);
                stand_quat_mul(by_offset, by_seam, both);
                /* The law only shortens a turn: a tick of it that turns the drawn pose further than
                   the offset's whole turn went past identity (a flip), whatever the seam matches. */
                float flip = stand_quat_angle_deg(law.rotation, t->local_offset_rot) - stand_quat_angle_deg(t->local_offset_rot, none);
                float turn_deg = stand_quat_angle_deg(both, none);
                turn_deg = !t->local_own_offset && flip > turn_deg ? flip : turn_deg;
                stand_metrics_local_correction(&st->metrics, e - 1u, (double)sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), (double)turn_deg);
            }
            t->local_valid = true;
            t->local_now = local;
            t->local_id = id;
            t->local_ticks_at = ep->ticks_run;
            memcpy(t->local_stepped, here, sizeof(here));
            memcpy(t->local_offset, offset, sizeof(offset));
            memcpy(t->local_stepped_rot, rot, sizeof(rot));
            memcpy(t->local_offset_rot, turn, sizeof(turn));
        }
    }
}

/* After a picture first plays a host-owned state with no render offset left, the hand-over can
   still show while its playback clock closes onto the new owner's timeline: at most 1.25 times the
   owner's pace (README "Playback") over the delay, and the tick that
   draws it. */
#define RETURN_SETTLE_TICKS (sync_ticks_of(SYNC_PLAYBACK_DELAY_S, BODY_SYNC_TICK_HZ) + 1u)

/* A window closed before its picture settled (the run's end, the body gone or taken again) saw
   the hand-over only in part: it counts as unmeasured, and a check of return_jump fails on it. */
static void close_return(body_sync_stand_t *st, handover_track_t *h) {
    if (h->open) {
        if (h->settled) {
            stand_metrics_return_jump(&st->metrics, h->guest, (stand_picture_t)h->picture, h->worst);
        } else {
            stand_metrics_return_unsettled(&st->metrics, h->guest);
        }
    }
    h->open = false;
}

/* The move of what a picture plays over this tick (body_sync_metrics.h, handover jump): a copy's
   owner path when its owner sends to it directly, else the body's own step. */
static void played_move(const body_sync_stand_t *st, const endpoint_t *ep, uint32_t slot, body_sync_id_t id, const body_sync_authority_t *a,
                        bool local, const handover_track_t *h, bool *played_valid, double *played, float move[3]) {
    float here[3], rot[4];
    pose_of(ep, slot, here, rot);
    for (int i = 0; i < 3; i++) {
        move[i] = here[i] - ep->tracks[slot].acted[i];
    }
    *played_valid = false;
    bool direct = !local && a->seat < st->endpoints && (ep->index == 0) != (a->seat == 0) && st->ep[a->seat].built;
    if (!direct || !body_sync_playback(ep->sync, id, played)) {
        return;
    }
    const owner_ring_t *ring = &st->ep[a->seat].rings[slot];
    float now[3], other[3];
    if (ring->id != id || !owner_at(ring, *played, now)) {
        return;
    }
    *played_valid = true;
    bool same = h->valid && h->id == id && h->seat == a->seat && h->played_valid && h->played <= *played;
    if (same && owner_at(ring, h->played, other)) {
        for (int i = 0; i < 3; i++) {
            move[i] = now[i] - other[i];
        }
    } else if (owner_at(ring, *played - 1.0, other)) {
        for (int i = 0; i < 3; i++) {
            move[i] = now[i] - other[i];
        }
    } else if (owner_at(ring, *played + 1.0, other)) {
        for (int i = 0; i < 3; i++) {
            move[i] = other[i] - now[i];
        }
    }
}

/* Every picture of every body across its handovers: a return to the host opens a window on each
   picture at the tick it shows the host as the owner, and the host's switch of a body it
   simulated to a guest's copy is taken at its tick (body_sync_metrics.h). */
static void sample_handover(body_sync_stand_t *st) {
    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            handover_track_t *h = &ep->handover[slot];
            stand_slot_t *s = ep->built ? &ep->world->slots[slot] : NULL;
            body_sync_id_t id = s ? stand_world_id(ep->world, slot) : BODY_SYNC_ID_NONE;
            body_sync_authority_t a;
            if (!s || !ep->active || !s->live || s->character || s->desc.motion == BODY_SYNC_MOTION_STATIC || !body_sync_authority(ep->sync, id, &a)) {
                close_return(st, h);
                h->valid = false;
                continue;
            }
            bool same = h->valid && h->id == id;
            if (same && h->ticks_at == ep->ticks_run) {
                continue; /* not stepped since */
            }
            if (!same) {
                close_return(st, h);
            }
            bool local = body_sync_is_local(ep->sync, id);
            float drawn[3], rot[4], move[3];
            bool played_valid;
            double played = 0.0;
            played_move(st, ep, slot, id, &a, local, h, &played_valid, &played, move);
            /* Several steps since the last sample (a catch-up) leave no one-tick move to measure, but
               a seat change across them is still a handover. */
            bool continues = same && ep->ticks_run == h->ticks_at + 1u;
            bool returned = same && h->seat != BODY_SYNC_SEAT_HOST && a.seat == BODY_SYNC_SEAT_HOST;
            drawn_pose(ep, slot, drawn, rot);
            double jump = (double)INFINITY;
            if (continues) {
                float d[3];
                for (int i = 0; i < 3; i++) {
                    d[i] = drawn[i] - h->drawn[i] - move[i];
                }
                jump = (double)sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            }
            if (returned) {
                close_return(st, h);
                h->open = true;
                h->settled = false;
                h->guest = (uint8_t)(e == 0 ? h->seat - 1u : e - 1u);
                h->picture = (uint8_t)(e == 0 ? STAND_PICTURE_HOST : e == h->seat ? STAND_PICTURE_OWN : STAND_PICTURE_OTHER);
                h->worst = 0.0;
            } else if (h->open && a.seat != BODY_SYNC_SEAT_HOST) {
                close_return(st, h); /* taken again */
            }
            if (h->open && isfinite(jump)) {
                h->worst = jump > h->worst ? jump : h->worst;
            }
            if (h->open && !h->settled) {
                float offset[3] = {0.0f, 0.0f, 0.0f}, turn[4];
                body_sync_render_offset(ep->sync, id, offset, turn);
                bool plays_host = e == 0 ? local : played_valid;
                if (plays_host && sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) <= REST_OFFSET_M) {
                    h->settled = true;
                    h->until = ep->ticks_run + RETURN_SETTLE_TICKS;
                }
            }
            if (h->open && h->settled && ep->ticks_run >= h->until) {
                close_return(st, h);
            }
            if (continues && e == 0 && h->local && !local && a.seat != BODY_SYNC_SEAT_HOST && a.seat < st->endpoints) {
                stand_metrics_switch_jump(&st->metrics, (uint32_t)a.seat - 1u, jump);
            }
            handover_track_t next = *h;
            next.id = id;
            next.valid = true;
            next.seat = a.seat;
            next.local = local;
            next.played_valid = played_valid;
            next.played = played;
            next.ticks_at = ep->ticks_run;
            memcpy(next.drawn, drawn, sizeof(drawn));
            *h = next;
        }
    }
}

/* How far a render offset may sit before its body counts as caught up: the rest read's 1 cm and
   2 degrees. */
#define CATCHUP_M 0.01f
#define CATCHUP_DEG 2.0f

/* The longest run of ticks a body is drawn off its physics by its render offset, on every body an
   endpoint draws: a guest's run is hers, the host's run of a body is the guest's that owns it or
   last did (a take-back glides on the host from that guest's picture). */
static void sample_catchup(body_sync_stand_t *st) {
    const float none[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built || !ep->active) {
            memset(ep->catchup, 0, sizeof(ep->catchup)); /* a run is of consecutive drawn ticks */
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            stand_slot_t *s = &ep->world->slots[slot];
            body_sync_id_t id = stand_world_id(ep->world, slot);
            if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC || id != ep->catchup_id[slot]) {
                ep->catchup[slot] = 0;
                ep->catchup_seat[slot] = 0;
                ep->catchup_id[slot] = s->live ? id : BODY_SYNC_ID_NONE;
                if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
                    continue;
                }
            }
            body_sync_authority_t a;
            if (body_sync_authority(ep->sync, id, &a) && a.seat != BODY_SYNC_SEAT_HOST && a.seat < st->endpoints) {
                ep->catchup_seat[slot] = a.seat;
            }
            float offset[3], turn[4];
            bool off = body_sync_render_offset(ep->sync, id, offset, turn) &&
                       (sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) > CATCHUP_M || stand_quat_angle_deg(turn, none) > CATCHUP_DEG);
            ep->catchup[slot] = off ? ep->catchup[slot] + 1u : 0u;
            uint32_t seat = e != 0 ? e : ep->catchup_seat[slot];
            if (off && seat != 0) {
                stand_metrics_catchup(&st->metrics, seat - 1u, ep->catchup[slot]);
            }
        }
    }
}

/* Every copy that its owner sends to directly, against that owner's own path. */
static void sample_playback(body_sync_stand_t *st) {
    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built || !ep->active) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            copy_track_t *t = &ep->tracks[slot];
            stand_slot_t *s = &ep->world->slots[slot];
            body_sync_id_t id = stand_world_id(ep->world, slot);
            body_sync_authority_t a;
            double played = 0.0;
            bool counts = s->live && s->desc.motion != BODY_SYNC_MOTION_STATIC && !body_sync_is_local(ep->sync, id) &&
                          body_sync_authority(ep->sync, id, &a) && a.seat < st->endpoints && (e == 0) != (a.seat == 0) &&
                          st->ep[a.seat].built && body_sync_playback(ep->sync, id, &played);
            float drawn[3], rot[4], truth[3];
            const owner_ring_t *ring = counts ? &st->ep[a.seat].rings[slot] : NULL;
            if (!counts || ring->id != id || !owner_at(ring, played, truth)) {
                t->valid = false;
                continue;
            }
            drawn_pose(ep, slot, drawn, rot);
            float offset[3], turn[4];
            body_sync_render_offset(ep->sync, id, offset, turn);
            bool offset_now = offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2] > REST_OFFSET_M * REST_OFFSET_M;
            uint32_t gi = e == 0 ? (uint32_t)a.seat - 1u : e - 1u;
            bool moved = t->valid && t->id == id && t->owner == a.seat && played >= t->played;
            /* The tick its owner changes (a catch) the drawn move is set against the new owner's move
               over one owner tick at the tick it shows, as the hand-over jump reads it: a flight
               caught moving is not a jump by its own speed. With no owner tick before, all of it
               is jump. A placement the offset takes moves nothing drawn. */
            if (t->valid && t->id == id && t->owner != a.seat) {
                float before[3], d[3];
                bool stepped = owner_at(ring, played - 1.0, before);
                for (int i = 0; i < 3; i++) {
                    d[i] = drawn[i] - t->drawn[i] - (stepped ? truth[i] - before[i] : 0.0f);
                }
                stand_metrics_correction(&st->metrics, gi, (double)sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            }
            float next[3];
            if (t->valid && t->id == id && t->owner == a.seat && played <= t->played && owner_at(ring, played + 1.0, next) &&
                stand_distance3(next, truth) > STAND_INV_MOVING_M) {
                stand_metrics_stall(&st->metrics, gi);
            }
            const endpoint_t *owner = &st->ep[a.seat];
            double behind = owner->ring_any ? (double)owner->ring_newest - played : 0.0;
            stand_metrics_playback(&st->metrics, gi, (double)stand_distance3(drawn, truth), path_error(ring, played, drawn), behind, moved,
                                   moved ? (double)stand_distance3(drawn, t->drawn) : 0.0, moved ? owner_move(ring, t->played, played, t->owner_at, truth) : 0.0,
                                   moved && (offset_now || t->offset));
            *t = (copy_track_t){.id = id, .valid = true, .owner = a.seat, .offset = offset_now, .played = played};
            memcpy(t->drawn, drawn, sizeof(drawn));
            memcpy(t->owner_at, truth, sizeof(truth));
        }
    }
}

/* The host's poses and ids at the first tick, on a reference run too: `expect moved` reads both. */
static void record_start(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    if (!st->started) {
        st->started = true;
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            float rot[4];
            if (host->world->slots[slot].live) {
                pose_of(host, slot, st->start_position[slot], rot);
            }
            st->start_id[slot] = stand_world_id(host->world, slot);
        }
    }
}

/* A path the scenario cut, stalled, deafened or flooded, or a guest still joining: its copies may
   stand and its rare block may lag for as long as that lasts. The host's impairment counts for all. */
static bool endpoint_impaired(const body_sync_stand_t *st, uint32_t e) {
    const endpoint_t *ep = &st->ep[e];
    return st->now < ep->kept.stall_until || st->now < ep->kept.deaf_until || st->now < ep->kept.flood_until || st->cut_until[e] != 0 ||
           ep->joining || ep->awaiting_table;
}

static bool path_impaired(const body_sync_stand_t *st, uint32_t g) { return endpoint_impaired(st, 0) || endpoint_impaired(st, g); }

static uint8_t locks_bits(b3MotionLocks l) {
    return (uint8_t)(l.linearX | l.linearY << 1 | l.linearZ << 2 | l.angularX << 3 | l.angularY << 4 | l.angularZ << 5);
}

/* What endpoint `ep` shows of a body's rare block. `owner_locks`: the locks are read off the
   owner's own body on the host's side, since a copy shows them only while dynamic. */
static stand_inv_rare_t rare_of(const body_sync_stand_t *st, const endpoint_t *ep, body_sync_id_t id, bool owner_locks) {
    stand_inv_rare_t r = {0};
    body_sync_authority_t a;
    r.bound = body_sync_authority(ep->sync, id, &a);
    if (!r.bound) {
        return r;
    }
    r.seat = a.seat;
    r.hold = (uint8_t)a.hold;
    r.holder = a.holder;
    r.base_kinematic = a.base_kinematic;
    r.flags = body_sync_flags(ep->sync, id);
    r.data_size = (uint8_t)body_sync_data(ep->sync, id, r.data, sizeof(r.data));
    const endpoint_t *at = ep;
    if (owner_locks) {
        at = a.seat < st->endpoints && st->ep[a.seat].built && st->ep[a.seat].active ? &st->ep[a.seat] : NULL;
    }
    const stand_slot_t *s = at ? stand_world_slot(at->world, id) : NULL;
    if (s && (owner_locks || b3Body_GetType(s->body) == b3_dynamicBody)) {
        r.locks_known = true;
        r.locks = locks_bits(b3Body_GetMotionLocks(s->body));
    }
    return r;
}

/* The rare block a copy plays against the host's, every durable field: who simulates the body,
   its hold, holder and base motion, its locks, flags and data. A body neither seam binds agrees. */
static bool rare_agrees(const body_sync_stand_t *st, const endpoint_t *ep, body_sync_id_t id) {
    stand_inv_rare_t h = rare_of(st, &st->ep[0], id, true), g = rare_of(st, ep, id, false);
    return stand_inv_rare_same(&h, &g);
}

static uint32_t rare_window(const body_sync_stand_t *st) {
    return STAND_INV_RARE_TICKS + 2u * (uint32_t)ceilf(st->one_way_max_ms * (float)BODY_SYNC_TICK_HZ / 1000.0f);
}

static void sample(body_sync_stand_t *st) {
    stand_metrics_begin_tick(&st->metrics);
    note_drives(st);
    endpoint_t *host = &st->ep[0];
    /* Every endpoint's own and drawn move of each body this tick, so a frozen copy can be told from
       a body at rest at its owner, whichever endpoint owns it. */
    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built || !ep->active) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            stand_slot_t *hs = &host->world->slots[slot];
            if (!hs->live || hs->desc.motion == BODY_SYNC_MOTION_STATIC) {
                continue;
            }
            body_sync_id_t id = stand_world_id(host->world, slot);
            if (!stand_world_slot(ep->world, id)) {
                continue;
            }
            float p[3], r[4], gp[3], gr[4];
            pose_of(ep, slot, p, r);
            drawn_pose(ep, slot, gp, gr);
            stand_inv_finite(&st->inv, st->now, e, slot, p, r);
            stand_inv_finite(&st->inv, st->now, e, slot, gp, gr);
            if (ep->hist_id[slot] != id) {
                ep->hist_id[slot] = id;
                ep->hist_n[slot] = 0;
                st->inv.still[e][slot] = 0;
                st->inv.disagree[e][slot] = 0;
            }
            const float zero[3] = {0.0f, 0.0f, 0.0f};
            float d[3] = {gp[0] - ep->prev_pos[slot][0], gp[1] - ep->prev_pos[slot][1], gp[2] - ep->prev_pos[slot][2]};
            float ds[3] = {p[0] - ep->prev_sim[slot][0], p[1] - ep->prev_sim[slot][1], p[2] - ep->prev_sim[slot][2]};
            bool known = ep->hist_n[slot] >= 1;
            ep->sim_moved[slot] = known ? delta_length(ds, zero) : 0.0f;
            ep->drawn_moved[slot] = known ? delta_length(d, zero) : 0.0f;
            if (e > 0) {
                uint32_t gi = e - 1;
                float hp[3], hr[4];
                pose_of(host, slot, hp, hr);
                stand_metrics_divergence(&st->metrics, gi, (double)stand_distance3(hp, gp), (double)stand_quat_angle_deg(hr, gr));
                bool copy = !body_sync_is_local(ep->sync, id);
                stand_inv_rare_tick(&st->inv, st->now, e, slot, rare_agrees(st, ep, id), path_impaired(st, e), rare_window(st));
                float moved_before = delta_length(ep->prev_delta[slot], zero);
                if (copy && ep->hist_n[slot] >= 2 && (ep->drawn_moved[slot] > 1e-6f || moved_before > 1e-6f)) {
                    stand_metrics_jerk(&st->metrics, gi, (double)delta_length(d, ep->prev_delta[slot]));
                }
            }
            memcpy(ep->prev_delta[slot], known ? d : zero, sizeof(d));
            memcpy(ep->prev_pos[slot], gp, sizeof(gp));
            memcpy(ep->prev_sim[slot], p, sizeof(p));
            ep->hist_n[slot] = ep->hist_n[slot] >= 2 ? 2 : (uint8_t)(ep->hist_n[slot] + 1);
        }
    }
    /* not_frozen: each body's owner, whichever endpoint simulates it, against every other copy. */
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *hs = &host->world->slots[slot];
        if (!hs->live || hs->desc.motion == BODY_SYNC_MOTION_STATIC) {
            continue;
        }
        body_sync_id_t id = stand_world_id(host->world, slot);
        stand_inv_view_t views[STAND_INV_ENDPOINTS] = {{0}};
        for (uint32_t e = 0; e < st->endpoints && e < STAND_INV_ENDPOINTS; e++) {
            endpoint_t *ep = &st->ep[e];
            if (!ep->built || !ep->active || st->left[e] || !stand_world_slot(ep->world, id) || ep->hist_id[slot] != id) {
                continue;
            }
            views[e] = (stand_inv_view_t){.present = true, .local = body_sync_is_local(ep->sync, id), .impaired = path_impaired(st, e),
                                          .sim_moved_m = ep->sim_moved[slot], .drawn_moved_m = ep->drawn_moved[slot]};
        }
        stand_inv_motion_tick(&st->inv, st->now, slot, views, st->endpoints < STAND_INV_ENDPOINTS ? st->endpoints : STAND_INV_ENDPOINTS);
    }
    sample_playback(st);
    sample_catchup(st);
    sample_handover(st);
    note_lost_takes(st);
    sample_aligned(st);
    sample_carry(st);
    sample_join(st);
    sample_local(st);
    stand_metrics_end_tick(&st->metrics);

    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *ep = &st->ep[g];
        uint32_t gi = g - 1;
        body_sync_traffic_t down, up;
        if (body_sync_traffic(host->sync, (uint8_t)g, &down)) {
            for (uint32_t k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
                stand_metrics_bytes(&st->metrics, gi, STAND_DIR_TO_GUEST, k, down.sent_bytes[k] - st->seam_prev[gi][0][k], st->now);
                st->seam_prev[gi][0][k] = down.sent_bytes[k];
            }
        }
        if (ep->built && body_sync_traffic(ep->sync, BODY_SYNC_SEAT_HOST, &up)) {
            for (uint32_t k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
                stand_metrics_bytes(&st->metrics, gi, STAND_DIR_TO_HOST, k, up.sent_bytes[k] - st->seam_prev[gi][1][k], st->now);
                st->seam_prev[gi][1][k] = up.sent_bytes[k];
            }
        }
        net_link_stats_t stats;
        if (coop_session_seated(host->session, (uint8_t)g) && net_link_stats(host->link, coop_session_peer(host->session, (uint8_t)g), &stats)) {
            stand_metrics_link(&st->metrics, gi, STAND_DIR_TO_GUEST, (double)stats.out_bytes_per_s);
        }
        if (ep->active && net_link_stats(ep->link, coop_session_peer(ep->session, BODY_SYNC_SEAT_HOST), &stats)) {
            stand_metrics_link(&st->metrics, gi, STAND_DIR_TO_HOST, (double)stats.out_bytes_per_s);
        }
    }

    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            stand_slot_t *s = &ep->world->slots[slot];
            /* The rules never knock a character, and a character's flag bits are its owner's
               game state, so they say nothing about a knockdown. */
            if (!s->live || s->character) {
                continue;
            }
            body_sync_id_t id = stand_world_id(ep->world, slot);
            /* A knockdown shown is a rising edge of the knocked bit as this endpoint reads it, so
               one shown twice counts twice; the host counts the knockdowns it applied. */
            bool knocked = e == 0 ? s->knocked : (body_sync_flags(ep->sync, id) & KNOCK_FLAG) != 0;
            if (ep->knock_id[slot] != id) {
                ep->knock_id[slot] = id;
                ep->knock_count[slot] = 0;
                ep->knock_seen[slot] = 0;
            }
            if (knocked && !ep->knock_seen[slot]) {
                ep->knock_count[slot]++;
            }
            ep->knock_seen[slot] = knocked ? 1 : 0;
            body_sync_authority_t a;
            bool pending = e != 0 && body_sync_authority(ep->sync, id, &a) && body_sync_is_local(ep->sync, id) && a.seat != e;
            ep->pending_since[slot] = pending ? (ep->pending_since[slot] ? ep->pending_since[slot] : st->now + 1) : 0;
        }
    }
}

static bool world_at_rest(const endpoint_t *ep) {
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        const stand_slot_t *s = &ep->world->slots[slot];
        if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
            continue;
        }
        float speed, spin;
        rest_motion(ep, slot, &speed, &spin);
        if (speed >= REST_SPEED || spin >= 0.5f) {
            return false;
        }
    }
    return true;
}

/* A copy whose render offset still slides or turns it is still moving on screen. */
static bool drawn_at_rest(const endpoint_t *ep) {
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        const stand_slot_t *s = &ep->world->slots[slot];
        float offset[3], turn[4];
        if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC || !body_sync_render_offset(ep->sync, stand_world_id(ep->world, slot), offset, turn)) {
            continue;
        }
        float w = fabsf(turn[3]) < 1.0f ? fabsf(turn[3]) : 1.0f;
        if (offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2] > REST_OFFSET_M * REST_OFFSET_M || 2.0f * acosf(w) > REST_OFFSET_RAD) {
            return false;
        }
    }
    return true;
}

/* Ownership has settled once every guest names what the host names for each body it shares: a
   handover still on its way is no rest, though every body lies still. */
static bool owners_settled(const body_sync_stand_t *st) {
    const endpoint_t *host = &st->ep[0];
    for (uint32_t g = 1; g < st->endpoints && host->built && !st->left[0]; g++) {
        const endpoint_t *ep = &st->ep[g];
        if (!ep->built || !ep->active || st->left[g]) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            const stand_slot_t *hs = &host->world->slots[slot];
            body_sync_id_t id = stand_world_id(host->world, slot);
            if (hs->live && hs->desc.motion != BODY_SYNC_MOTION_STATIC && stand_world_slot(ep->world, id) && !rare_agrees(st, ep, id)) {
                return false;
            }
        }
    }
    return true;
}

/* Every player idle and every endpoint's world still, drawn poses included: a guest still
   simulating its own throw is not rest, though the host's copy of it may stand frozen. */
static bool all_at_rest(const body_sync_stand_t *st) {
    if (!st->local && !owners_settled(st)) {
        return false;
    }
    for (uint32_t p = 0; p < BODY_SYNC_PLAYERS_MAX; p++) {
        if (stand_schedule_active(&st->schedule, (uint8_t)p) >= 0) {
            return false;
        }
    }
    for (uint32_t e = 0; e < st->endpoints; e++) {
        if (st->ep[e].built && st->ep[e].active && (!world_at_rest(&st->ep[e]) || !drawn_at_rest(&st->ep[e]))) {
            return false;
        }
    }
    return true;
}

/* Ticks an endpoint has run once the stand has run `stand_ticks`: its own rate, on virtual time. */
static uint32_t due(const endpoint_t *ep, uint32_t stand_ticks) {
    return ep->rate_mhz == 0 ? stand_ticks : (uint32_t)(((uint64_t)stand_ticks * ep->rate_mhz) / (BODY_SYNC_TICK_HZ * 1000ull));
}

static bool items_over(const body_sync_stand_t *st) {
    if (!stand_schedule_done(&st->schedule)) {
        return false;
    }
    for (uint32_t e = 0; e < st->endpoints; e++) {
        const endpoint_t *ep = &st->ep[e];
        if (st->now < ep->kept.stall_until || st->now < ep->kept.deaf_until || st->cut_until[e] != 0 || ep->joining || ep->awaiting_table ||
            (ep->active && ep->ticks_run < due(ep, st->now))) {
            return false;
        }
    }
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        if (st->actions[i].awaiting) {
            return false;
        }
    }
    return true;
}

/* Each `expect pace` walk's progress this tick, on the world that simulates its character: its
   start distance to the point less the nearest it has come, from the tick it started through the
   tick it ended. */
static int32_t label_index(const body_sync_stand_t *st, const char *label);

static void record_pace(body_sync_stand_t *st) {
    for (uint32_t i = 0; i < st->scenario.expect_count; i++) {
        const body_sync_expect_t *x = &st->scenario.expects[i];
        int32_t index = x->kind == BODY_SYNC_EXPECT_PACE ? label_index(st, x->labels[0]) : -1;
        if (index < 0 || !st->pace[i] || st->pace_closed[i] || !st->actions[index].started) {
            continue;
        }
        const action_track_t *t = &st->actions[index];
        const body_sync_action_t *a = &st->scenario.actions[index];
        endpoint_t *ep = st->local ? &st->ep[0] : &st->ep[a->player];
        stand_character_t *c = ep->built ? player_character(st, ep, a->player) : NULL;
        uint32_t k = st->now - t->start_tick;
        if (!c || !c->present || k >= BODY_SYNC_STAND_TICKS_MAX) {
            st->pace_closed[i] = true;
            continue;
        }
        float at[3];
        stand_character_position(c, ep->world, at);
        float dx = a->target.point[0] - at[0], dz = a->target.point[2] - at[2], d = sqrtf(dx * dx + dz * dz);
        if (st->pace_len[i] == 0) {
            st->pace_start[i] = st->pace_best[i] = d;
        }
        st->pace_best[i] = d < st->pace_best[i] ? d : st->pace_best[i];
        for (uint32_t j = st->pace_len[i]; j <= k; j++) {
            st->pace[i][j] = st->pace_start[i] - st->pace_best[i];
        }
        st->pace_len[i] = k + 1u;
        st->pace_closed[i] = t->ended;
    }
}

/* The player whose character carries the scene body `name` on `ep`, -1 for none. */
static int32_t holder_player(const body_sync_stand_t *st, const endpoint_t *ep, const char *name) {
    body_sync_id_t id = body_id_by_name(st, ep, name);
    body_sync_authority_t a;
    if (!id || !body_sync_authority(ep->sync, id, &a) || a.holder == BODY_SYNC_ID_NONE) {
        return -1;
    }
    for (uint32_t p = 0; p < st->scene.player_count; p++) {
        if (a.holder == stand_world_id(ep->world, character_slot(st, p))) {
            return (int32_t)p;
        }
    }
    return -1;
}

/* `expect held`: a player's own world shows her grab before the host answers it, so only the other
   endpoints say whose hand the body was in. */
static void record_held(body_sync_stand_t *st) {
    for (uint32_t i = 0; i < st->scenario.expect_count; i++) {
        const body_sync_expect_t *x = &st->scenario.expects[i];
        if (x->kind != BODY_SYNC_EXPECT_HELD) {
            continue;
        }
        int32_t same = -1;
        bool all = true;
        for (uint32_t e = 0; e < st->endpoints; e++) {
            const endpoint_t *ep = &st->ep[e];
            int32_t p = ep->active && ep->built ? holder_player(st, ep, x->body) : -1;
            if (p >= 0 && (uint32_t)p != e) {
                st->held_shown[i] |= (uint8_t)(1u << p);
            }
            all = all && p >= 0 && (same < 0 || p == same);
            same = p >= 0 ? p : same;
        }
        if (all && same >= 0 && st->held_all[i] == 0 && (x->players & (1u << same))) {
            st->held_all[i] = (uint8_t)(same + 1);
            st->held_tick[i] = st->now;
        }
    }
}

/* Ticks after a seat's end in which a body she owned then is still named hers on the host. */
static void watch_orphans(body_sync_stand_t *st) {
    endpoint_t *host = &st->ep[0];
    for (uint32_t g = 1; g < st->endpoints && host->built; g++) {
        for (uint32_t slot = 0; st->orphan_gone[g] && slot < STAND_BODIES_MAX; slot++) {
            body_sync_authority_t a;
            if (st->orphan_slot[g][slot] && host->world->slots[slot].live &&
                body_sync_authority(host->sync, stand_world_id(host->world, slot), &a) && a.seat == g) {
                st->orphan_ticks[g]++;
                break;
            }
        }
    }
}

bool body_sync_stand_tick(body_sync_stand_t *st) {
    if (!st || st->ended) {
        return false;
    }
    uint32_t t = st->now;
    const body_sync_net_event_t *e;
    while ((e = stand_schedule_net(&st->schedule, t)) != NULL) {
        fire_net(st, e);
    }
    for (uint32_t g = 1; g < st->endpoints; g++) {
        if (st->cut_until[g] != 0 && t >= st->cut_until[g]) {
            if (st->ep[g].link) {
                net_link_sim_set_cut(st->sim, st->ep[g].link, false);
            }
            st->cut_until[g] = 0;
        }
    }
    net_link_sim_advance(st->sim, 1.0 / (double)BODY_SYNC_TICK_HZ);
    net_link_capture_set_time(st->capture, net_link_sim_time(st->sim));
    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *ep = &st->ep[g];
        if (ep->joining) {
            try_join(st, (uint8_t)g);
        }
        /* A join that holds no table in time ends; the guest stays away and the checks say so. */
        if ((ep->joining || ep->awaiting_table) && t - ep->join_tick > CONNECT_TICKS_MAX) {
            guest_leave(st, (uint8_t)g);
        }
    }
    for (uint32_t i = 0; i < st->endpoints; i++) {
        endpoint_t *ep = &st->ep[i];
        if (!ep->active || t < ep->kept.stall_until) {
            continue;
        }
        for (uint32_t n = 0; n < CATCH_UP_MAX && ep->active && ep->ticks_run < due(ep, t + 1u); n++) {
            endpoint_tick(st, ep);
        }
    }
    for (uint32_t i = 0; i < st->endpoints; i++) {
        rebuild_view(&st->ep[i]);
    }
    record_start(st);
    watch_orphans(st);
    if (!st->local) {
        sample(st);
        track_actions(st);
        watch_late(st);
        record_held(st);
    }
    record_pace(st);
    st->rest_run = all_at_rest(st) ? st->rest_run + 1 : 0;
    st->now++;
    if (!st->items_done && items_over(st)) {
        st->items_done = true;
        st->done_tick = st->now;
        /* Rest counts only once nothing more is scheduled: a copy frozen by a cut looks still. */
        st->rest_run = 0;
    }
    if (st->scenario.has_end) {
        st->ended = st->now >= st->scenario.end_tick;
    } else if (st->items_done) {
        if (st->rest_run >= REST_TICKS) {
            st->ended = true;
            st->rest_tick = t;
        } else if (st->now - st->done_tick >= st->scenario.settle_ticks) {
            st->ended = true;
        }
    }
    if (st->now >= BODY_SYNC_STAND_TICKS_MAX) {
        st->ended = true;
    }
    for (uint32_t i = 0; st->ended && i < st->endpoints; i++) {
        for (uint32_t b = 0; b < STAND_BODIES_MAX; b++) {
            close_return(st, &st->ep[i].handover[b]); /* a window the run's end cut short */
        }
    }
    return !st->ended;
}

/* ---- checks ---- */

static void check_detail(body_sync_check_metrics_t *c, const char *text) {
    if (!c->detail[0]) {
        snprintf(c->detail, sizeof(c->detail), "%s", text);
    }
}

static const char *body_label(const body_sync_stand_t *st, uint32_t slot, char *buffer, size_t size) {
    if (slot < st->scene.body_count && st->scene.bodies[slot].name[0]) {
        return st->scene.bodies[slot].name;
    }
    if (slot >= st->scene.body_count && slot < st->scene.body_count + st->scene.player_count) {
        snprintf(buffer, size, "p%u", slot - st->scene.body_count);
    } else {
        snprintf(buffer, size, "slot %u", slot);
    }
    return buffer;
}

static bool expects_left(const body_sync_stand_t *st, uint32_t g) {
    for (uint32_t i = 0; i < st->scenario.expect_count; i++) {
        if (st->scenario.expects[i].kind == BODY_SYNC_EXPECT_LEFT && st->scenario.expects[i].endpoint == g) {
            return true;
        }
    }
    return false;
}

/* An endpoint away at the end is out of the checks that compare it: by the scenario's word (expect
   left), or as an offender, since a check that skips it silently passes on nothing. */
static bool guest_out(const body_sync_stand_t *st, uint32_t g, body_sync_check_metrics_t *c, uint32_t *offenders) {
    if (!st->left[g]) {
        return false;
    }
    if (!expects_left(st, g)) {
        char text[BODY_SYNC_ERROR_TEXT_MAX];
        if (g == 0) {
            snprintf(text, sizeof(text), "host left at tick %u", st->left_tick[g]);
        } else {
            snprintf(text, sizeof(text), "g%u left at tick %u", g, st->left_tick[g]);
        }
        check_detail(c, text);
        (*offenders)++;
    }
    return true;
}

static bool moving_slot(const stand_world_t *w, uint32_t slot) {
    return w->slots[slot].live && w->slots[slot].desc.motion != BODY_SYNC_MOTION_STATIC;
}

/* An endpoint away at the end is out of the invariants: by the scenario's word (expect left), or as
   an offender, since a check that skips it silently passes on nothing. */
static bool inv_out(body_sync_stand_t *st, uint32_t e, stand_inv_kind_t kind) {
    if (!st->left[e]) {
        return false;
    }
    if (!expects_left(st, e)) {
        char text[BODY_SYNC_ERROR_TEXT_MAX];
        if (e == 0) {
            snprintf(text, sizeof(text), "host left at tick %u", st->left_tick[e]);
        } else {
            snprintf(text, sizeof(text), "g%u left at tick %u", e, st->left_tick[e]);
        }
        stand_inv_offend(&st->inv, kind, text);
    }
    return true;
}

/* At rest every guest's picture of every moving body lies on the host's. A hard end may stop
   mid-motion: with no rest there it compares nothing; a run that spent its settle time without
   rest fails. */
static void inv_at_rest(body_sync_stand_t *st) {
    stand_inv_t *inv = &st->inv;
    char text[BODY_SYNC_ERROR_TEXT_MAX], name[32];
    if (st->rest_run < REST_TICKS) {
        /* A hard end shorter than the settle time (a build check of a few ticks) asks for no rest. */
        if (!st->scenario.has_end || st->scenario.end_tick >= st->scenario.settle_ticks) {
            stand_inv_offend(inv, STAND_INV_AT_REST, "the run ended before every world came to rest");
        }
        return;
    }
    endpoint_t *host = &st->ep[0];
    bool no_reference = inv_out(st, 0, STAND_INV_AT_REST);
    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *ep = &st->ep[g];
        if (inv_out(st, g, STAND_INV_AT_REST) || !ep->built || no_reference) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            bool on_host = moving_slot(host->world, slot), on_guest = moving_slot(ep->world, slot);
            if (!on_host && !on_guest) {
                continue;
            }
            if (!on_host || !on_guest || stand_world_id(host->world, slot) != stand_world_id(ep->world, slot)) {
                snprintf(text, sizeof(text), on_host ? "g%u lacks %s" : "only g%u has %s", g, body_label(st, slot, name, sizeof(name)));
                stand_inv_offend(inv, STAND_INV_AT_REST, text);
                continue;
            }
            float hp[3], hr[4], gp[3], gr[4];
            pose_of(host, slot, hp, hr);
            drawn_pose(ep, slot, gp, gr);
            stand_inv_at_rest(inv, g, slot, hp, hr, gp, gr);
        }
    }
}

/* Whether the scenario expects the action labelled `label` to end refused (`expect result` or
   `expect one_of` with that outcome). */
static bool refusal_expected(const body_sync_stand_t *st, const char *label) {
    for (uint32_t i = 0; label[0] && i < st->scenario.expect_count; i++) {
        const body_sync_expect_t *x = &st->scenario.expects[i];
        if ((x->kind != BODY_SYNC_EXPECT_RESULT && x->kind != BODY_SYNC_EXPECT_ONE_OF) || x->outcome != BODY_SYNC_OUTCOME_REFUSED) {
            continue;
        }
        for (uint32_t k = 0; k < x->label_count; k++) {
            if (strcmp(x->labels[k], label) == 0) {
                return true;
            }
        }
    }
    return false;
}

/* The claim timeouts of guest `g` the scenario expects: each matched to a grab whose refusal the
   scenario names. */
static uint32_t timeouts_expected(const body_sync_stand_t *st, uint32_t g) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        n += st->actions[i].timed_out && st->scenario.actions[i].player == g && refusal_expected(st, st->scenario.actions[i].label) ? 1u : 0u;
    }
    return n;
}

/* One owner: every endpoint's bookkeeping of a body matches what its world does with it, at any
   tick a move of authority happened and at the end; once settled, exactly one endpoint simulates
   each body and all name the same seat. */
static void inv_one_owner(body_sync_stand_t *st) {
    stand_inv_t *inv = &st->inv;
    char text[BODY_SYNC_ERROR_TEXT_MAX], name[32];
    for (uint32_t e = 0; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (inv_out(st, e, STAND_INV_ONE_OWNER) || !ep->built) {
            continue;
        }
        for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
            stand_slot_t *s = &ep->world->slots[slot];
            if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
                continue;
            }
            body_sync_id_t id = stand_world_id(ep->world, slot);
            float p[3], r[4];
            pose_of(ep, slot, p, r);
            const char *why = NULL;
            for (int i = 0; i < 3 && !why; i++) {
                if (p[i] < st->scene.bounds_min[i] || p[i] > st->scene.bounds_max[i]) {
                    why = "outside the bounds";
                }
            }
            body_sync_authority_t a;
            bool bound = body_sync_authority(ep->sync, id, &a);
            bool mine = bound && body_sync_is_local(ep->sync, id);
            if (!why && mine && b3Body_GetType(s->body) == b3_kinematicBody && !(s->desc.route != BODY_SYNC_ROUTE_NONE && !s->knocked) &&
                ep->character.held != id) {
                why = "kinematic with no holder";
            }
            if (!why && mine && a.holder != BODY_SYNC_ID_NONE && ep->character.held != id) {
                why = "names a holder that does not hold it";
            }
            if (!why && e == 0 && bound && a.seat != BODY_SYNC_SEAT_HOST && a.seat < BODY_SYNC_ENDPOINTS_MAX && st->left[a.seat]) {
                why = "under a seat that has left";
            }
            if (!why && e != 0 && ep->pending_since[slot] && st->now - ep->pending_since[slot] >= STUCK_TICKS) {
                why = "a claim unanswered for 2 s";
            }
            if (why) {
                snprintf(text, sizeof(text), "endpoint %u %s: %s", e, body_label(st, slot, name, sizeof(name)), why);
                stand_inv_offend(inv, STAND_INV_ONE_OWNER, text);
            }
        }
    }
    for (uint32_t k = 0; k < st->move_offenders; k++) {
        stand_inv_offend(inv, STAND_INV_ONE_OWNER, st->move_detail);
    }
    /* The seam ends a claim the host never answered (body_sync_claim's limit): the grab did not
       hang, but the answer went missing. Only a grab whose refusal the scenario expects may end
       so. Both counts span every session of the guest: a rejoin neither hides an earlier
       session's unexpected timeout nor lends its expected ones to the next. */
    for (uint32_t e = 1; e < st->endpoints; e++) {
        body_sync_traffic_t t;
        uint32_t expected = timeouts_expected(st, e);
        guest_seam_traffic(&st->ep[e], &t);
        if (st->ep[e].built && !st->left[e] && t.claim_timeouts > expected) {
            snprintf(text, sizeof(text), "endpoint %u: %u claims unanswered past the limit, ended as refused, %u of them expected", e,
                     t.claim_timeouts, expected);
            stand_inv_offend(inv, STAND_INV_ONE_OWNER, text);
        }
    }
    /* Owners are judged at rest, or at an end that never rested once the scheduled items are over
       by a rare window: a handover then still in flight is one the rare check would have failed. */
    endpoint_t *host = &st->ep[0];
    bool settled = st->rest_run >= REST_TICKS || (st->items_done && st->now >= st->done_tick + rare_window(st));
    if (!settled || st->left[0]) {
        return;
    }
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        body_sync_id_t id = stand_world_id(host->world, slot);
        body_sync_authority_t owner;
        if (!moving_slot(host->world, slot) || !body_sync_authority(host->sync, id, &owner)) {
            continue;
        }
        uint32_t local = 0;
        bool agree = true;
        for (uint32_t e = 0; e < st->endpoints; e++) {
            endpoint_t *ep = &st->ep[e];
            body_sync_authority_t a;
            if (!ep->built || st->left[e] || !stand_world_slot(ep->world, id)) {
                continue;
            }
            local |= body_sync_is_local(ep->sync, id) ? 1u << e : 0u;
            agree = agree && (!body_sync_authority(ep->sync, id, &a) || a.seat == owner.seat);
        }
        stand_inv_one_owner(inv, slot, local, agree);
    }
}

static uint32_t knock_effects_on(const body_sync_stand_t *st, uint32_t target) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < st->effect_count; i++) {
        n += st->effects[i].kind == STAND_EFFECT_KNOCK && st->effects[i].target == target ? 1u : 0u;
    }
    return n;
}

static void inv_effects(body_sync_stand_t *st) {
    stand_inv_t *inv = &st->inv;
    char text[BODY_SYNC_ERROR_TEXT_MAX];
    bool out[BODY_SYNC_ENDPOINTS_MAX] = {false};
    for (uint32_t e = 1; e < st->endpoints; e++) {
        out[e] = inv_out(st, e, STAND_INV_EFFECTS_ONCE);
    }
    endpoint_t *host = &st->ep[0];
    for (uint32_t e = 0; e < st->endpoints; e++) {
        if (st->ep[e].kept.records_lost > 0) {
            snprintf(text, sizeof(text), "%s lost %u records to a full queue", e == 0 ? "host" : "a guest", st->ep[e].kept.records_lost);
            stand_inv_offend(inv, STAND_INV_EFFECTS_ONCE, text);
        }
    }
    /* On the host: every body knocked down exactly once, by exactly one accepted claim. */
    for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
        const stand_slot_t *s = &host->world->slots[slot];
        body_sync_id_t id = stand_world_id(host->world, slot);
        uint32_t effects = knock_effects_on(st, id);
        if (s->live && (s->knock_events > 0 || effects > 0)) {
            snprintf(text, sizeof(text), "host: knockdown of slot %u", slot);
            stand_inv_effect(inv, text, 1, s->knock_events);
            snprintf(text, sizeof(text), "host: the claim that knocked slot %u", slot);
            stand_inv_effect(inv, text, 1, effects);
        }
    }
    for (uint32_t i = 0; i < st->effect_count; i++) {
        const effect_t *f = &st->effects[i];
        uint32_t slot = body_sync_id_slot(f->target);
        if (f->dropped > 0) {
            snprintf(text, sizeof(text), "the break of slot %u lost %u of its spawns", slot, f->dropped);
            stand_inv_offend(inv, STAND_INV_EFFECTS_ONCE, text);
        }
        for (uint32_t e = 1; e < st->endpoints; e++) {
            endpoint_t *ep = &st->ep[e];
            if (out[e] || !ep->built) {
                continue;
            }
            if (f->kind == STAND_EFFECT_KNOCK && stand_world_slot(ep->world, f->target)) {
                snprintf(text, sizeof(text), "g%u: knockdown of slot %u", e, slot);
                stand_inv_effect(inv, text, 1, ep->knock_id[slot] == f->target ? (uint32_t)ep->knock_count[slot] : 0u);
            }
            if (f->kind == STAND_EFFECT_BREAK) {
                if (stand_world_slot(ep->world, f->target)) {
                    snprintf(text, sizeof(text), "g%u: broken slot %u still there", e, slot);
                    stand_inv_offend(inv, STAND_INV_EFFECTS_ONCE, text);
                }
                for (uint32_t k = 0; k < f->spawn_count; k++) {
                    uint32_t s = body_sync_id_slot(f->spawns[k]);
                    bool there = stand_world_slot(ep->world, f->spawns[k]) && ep->spawn_id[s] == f->spawns[k];
                    snprintf(text, sizeof(text), "g%u: spawn of slot %u", e, s);
                    stand_inv_effect(inv, text, 1, there ? (uint32_t)ep->spawn_count[s] : 0u);
                }
            }
        }
    }
    for (uint32_t e = 1; e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        for (uint32_t slot = 0; ep->built && !out[e] && slot < STAND_BODIES_MAX; slot++) {
            if (ep->knock_count[slot] > 1) {
                snprintf(text, sizeof(text), "g%u: knockdown of slot %u", e, slot);
                stand_inv_effect(inv, text, 1, (uint32_t)ep->knock_count[slot]);
            }
        }
    }
    /* A `send` a session took arrives once at that endpoint, unless that session ended first (its
       next one owes nothing of the old, so one arrival or none passes), and nowhere it was not sent. */
    out[0] = inv_out(st, 0, STAND_INV_EFFECTS_ONCE);
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        if (st->scenario.actions[i].verb != BODY_SYNC_VERB_SEND) {
            continue;
        }
        for (uint32_t e = 0; e < st->endpoints; e++) {
            bool sent = (st->blob_due[i] >> e) & 1u;
            bool owed = sent && st->blob_session[i][e] == st->sessions[e] && !out[e];
            uint32_t got = st->blob_got[i][e];
            snprintf(text, sizeof(text), "%s: the record of action %u", e == 0 ? "host" : e == 1 ? "g1" : e == 2 ? "g2" : "g3", i);
            stand_inv_effect(inv, text, owed || (sent && got == 1) ? 1u : 0u, got);
        }
    }
}

/* The invariants judged at the end, after the ones the run latched tick by tick, as report
   checks after the scenario's own. Evaluating again judges the end again, not twice. */
static void judge_invariants(body_sync_stand_t *st, body_sync_report_t *r) {
    stand_inv_reset(&st->inv, STAND_INV_ONE_OWNER);
    stand_inv_reset(&st->inv, STAND_INV_AT_REST);
    stand_inv_reset(&st->inv, STAND_INV_EFFECTS_ONCE);
    if (!st->local) {
        inv_one_owner(st);
        inv_at_rest(st);
        inv_effects(st);
    }
    for (uint32_t k = 0; k < STAND_INV_COUNT; k++) {
        const stand_inv_verdict_t *v = &st->inv.verdict[k];
        body_sync_check_metrics_t *c = &r->checks[r->check_count++];
        c->kind = (body_sync_expect_kind_t)(BODY_SYNC_EXPECT_FINITE + k);
        c->passed = v->offences == 0;
        c->value = (double)v->offences;
        c->limit = 0.0;
        if (v->offences > 0) {
            snprintf(c->detail, sizeof(c->detail), "%s (%u offences)", v->first, v->offences);
        }
        r->passed = r->passed && c->passed;
    }
}

static const char *endpoint_name(uint32_t e, char *buffer, size_t size) {
    if (e == 0) {
        snprintf(buffer, size, "host");
    } else {
        snprintf(buffer, size, "g%u", e);
    }
    return buffer;
}

/* Every cue played exactly once where it is due and nowhere else, each origin's in its order. */
static void check_cues(body_sync_stand_t *st, body_sync_check_metrics_t *c) {
    uint32_t offenders = 0, plays = 0, due = 0, echoes = 0;
    char text[BODY_SYNC_ERROR_TEXT_MAX], who[8];
    bool out[BODY_SYNC_ENDPOINTS_MAX] = {false};
    for (uint32_t e = 1; e < st->endpoints; e++) {
        out[e] = guest_out(st, e, c, &offenders);
    }
    if (st->cue_unrecorded > 0) {
        offenders++;
        snprintf(text, sizeof(text), "%u cues played that the run did not record", st->cue_unrecorded);
        check_detail(c, text);
    }
    for (uint32_t i = 0; i < st->cue_count; i++) {
        const cue_entry_t *f = &st->cues[i];
        for (uint32_t e = 0; e < st->endpoints; e++) {
            if (!st->ep[e].built || out[e]) {
                continue;
            }
            uint32_t want = (f->due >> e) & 1u, got = f->plays[e];
            plays += got;
            due += want;
            if (got != want) {
                offenders++;
                snprintf(text, sizeof(text), "%s played cue %u:%u %u times, expected %u", endpoint_name(e, who, sizeof(who)), f->id.origin,
                         f->id.sequence, got, want);
                check_detail(c, text);
            }
        }
    }
    for (uint32_t e = 0; e < st->endpoints; e++) {
        const endpoint_t *ep = &st->ep[e];
        if (!ep->built || out[e]) {
            continue;
        }
        echoes += ep->kept.cue_echoes;
        if (st->cue_order[e] > 0) {
            offenders++;
            snprintf(text, sizeof(text), "%s played %u cues after a newer one of their origin", endpoint_name(e, who, sizeof(who)), st->cue_order[e]);
            check_detail(c, text);
        }
        if (ep->kept.cue_refused > 0) {
            offenders++;
            snprintf(text, sizeof(text), "%s refused %u cues", endpoint_name(e, who, sizeof(who)), ep->kept.cue_refused);
            check_detail(c, text);
        }
        if (ep->kept.cue_implausible > 0) {
            offenders++;
            snprintf(text, sizeof(text), "%s refused %u cues stamped far from its picture of their origin", endpoint_name(e, who, sizeof(who)),
                     ep->kept.cue_implausible);
            check_detail(c, text);
        }
    }
    if (offenders == 0) {
        snprintf(text, sizeof(text), "%u cues, %u plays of %u due, %u own cues back unplayed", st->cue_count, plays, due, echoes);
        check_detail(c, text);
    }
    c->value = (double)offenders;
    c->limit = 0.0;
    c->passed = offenders == 0;
}

/* The scene body's knockdown or break, applied on the host, shown once by every guest that stayed:
   effects_once holds what was applied to every endpoint, this holds that the effect happened. */
static void check_held(const body_sync_stand_t *st, uint32_t i, const body_sync_expect_t *x, body_sync_check_metrics_t *c) {
    uint8_t shown = (uint8_t)(st->held_shown[i] & x->players), all = st->held_all[i];
    uint32_t count = 0;
    char names[32] = "";
    for (uint32_t p = 0; p < BODY_SYNC_PLAYERS_MAX; p++) {
        if (shown & (1u << p)) {
            count++;
            size_t at = strlen(names);
            snprintf(names + at, sizeof(names) - at, "%sp%u", at ? " " : "", p);
        }
    }
    c->passed = all != 0 && shown == (uint8_t)(1u << (all - 1u));
    c->value = (double)count;
    c->limit = 1.0;
    if (all == 0) {
        snprintf(c->detail, sizeof(c->detail), "%s never in one hand on every endpoint at once", x->body);
    } else if (!c->passed) {
        snprintf(c->detail, sizeof(c->detail), "%s shown in the hands of %s", x->body, names);
    } else {
        snprintf(c->detail, sizeof(c->detail), "%s in p%u's hand on every endpoint at tick %u", x->body, all - 1u, st->held_tick[i]);
    }
}

static void check_effect(body_sync_stand_t *st, const body_sync_expect_t *x, body_sync_check_metrics_t *c) {
    uint32_t index = body_sync_scene_find_body(&st->scene, x->body);
    body_sync_id_t id = index < STAND_BODIES_MAX ? st->start_id[index] : BODY_SYNC_ID_NONE;
    const effect_t *f = NULL;
    for (uint32_t i = 0; id != BODY_SYNC_ID_NONE && i < st->effect_count && !f; i++) {
        if ((st->effects[i].kind == STAND_EFFECT_KNOCK || st->effects[i].kind == STAND_EFFECT_BREAK) && st->effects[i].target == id) {
            f = &st->effects[i];
        }
    }
    uint32_t offenders = 0, shown = 0, guests = 0;
    char text[BODY_SYNC_ERROR_TEXT_MAX];
    if (!f) {
        offenders++;
        snprintf(text, sizeof(text), "%s: no effect took it on the host", x->body);
        check_detail(c, text);
    }
    uint32_t slot = body_sync_id_slot(id);
    for (uint32_t e = 1; f && e < st->endpoints; e++) {
        endpoint_t *ep = &st->ep[e];
        if (!ep->built || guest_out(st, e, c, &offenders)) {
            continue;
        }
        guests++;
        bool ok = f->kind == STAND_EFFECT_KNOCK ? ep->knock_id[slot] == id && ep->knock_count[slot] == 1 : !stand_world_slot(ep->world, id);
        if (ok) {
            shown++;
        } else {
            offenders++;
            snprintf(text, sizeof(text), "g%u: %s not %s", e, x->body, f->kind == STAND_EFFECT_KNOCK ? "knocked down once" : "gone");
            check_detail(c, text);
        }
    }
    if (offenders == 0) {
        snprintf(text, sizeof(text), "%s %s on the host and %u of %u guests", x->body, f->kind == STAND_EFFECT_KNOCK ? "knocked down" : "broken",
                 shown, guests);
        check_detail(c, text);
    }
    c->value = (double)offenders;
    c->limit = 0.0;
    c->passed = offenders == 0;
}

static int32_t label_index(const body_sync_stand_t *st, const char *label) {
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        if (strcmp(st->scenario.actions[i].label, label) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

/* The ticks the network may hold back what the walker meets, against the reference where every
   player shares one world: another guest's body crosses two one-way paths (to the host, which
   relays it at once, and on to her) and her playback delay (SYNC_PLAYBACK_DELAY_S); a cut, a
   stall or a deaf spell holds a path for its length on top. Her own steps and her answers to
   what she touches are local on both runs, so nothing else of the sync may slow her. */
static uint32_t pace_lag_ticks(const body_sync_stand_t *st) {
    uint32_t way = (uint32_t)ceilf(st->one_way_max_ms * (float)BODY_SYNC_TICK_HZ / 1000.0f);
    return 2u * way + sync_ticks_of(SYNC_PLAYBACK_DELAY_S, BODY_SYNC_TICK_HZ) + st->frozen_max;
}

static body_sync_stand_t *create_stand(const body_sync_stand_config_t *config, bool local, body_sync_error_t *error);

/* A reference for pace check `i`, once the run has ended: the same scenario, seed and modes on the
   host's world alone, every player's character local there, no network, and every player but the
   walker acting `shift` ticks late. Returns its walk's progress, NULL when it never ran. */
static float *pace_reference(body_sync_stand_t *st, uint32_t i, uint8_t walker, uint32_t shift, uint32_t *len) {
    body_sync_stand_config_t config = {.scene = &st->scene, .scenario = &st->scenario, .override_seed = true, .seed = st->seed};
    memcpy(config.start_tick, st->start_tick, sizeof(config.start_tick));
    body_sync_error_t error;
    body_sync_stand_t *ref = create_stand(&config, true, &error);
    *len = 0;
    if (!ref) {
        return NULL;
    }
    ref->ref_walker = walker;
    ref->ref_shift = shift;
    while (body_sync_stand_tick(ref)) {
    }
    float *out = ref->pace[i];
    *len = ref->pace_len[i];
    ref->pace[i] = NULL;
    body_sync_stand_destroy(ref);
    return out;
}

/* A scene body's travel on `ep`'s world from the first tick to now; negative when it is gone. */
static double travel_of(const body_sync_stand_t *st, const endpoint_t *ep, const char *name) {
    body_sync_id_t id = body_id_by_name(st, ep, name);
    if (id == BODY_SYNC_ID_NONE || !stand_world_slot(ep->world, id)) {
        return -1.0;
    }
    float at[3], rot[4];
    pose_of(ep, body_sync_id_slot(id), at, rot);
    return (double)stand_distance3(at, st->start_position[body_sync_id_slot(id)]);
}

/* `expect moved ... solo`: the pace reference with nobody late, so every body meets what it
   would in one world with no network, the solo game the sync must not outdo. */
static void solo_reference(body_sync_stand_t *st) {
    st->solo_ran = true;
    for (uint32_t b = 0; b < STAND_BODIES_MAX; b++) {
        st->solo_travel[b] = -1.0;
    }
    body_sync_stand_config_t config = {.scene = &st->scene, .scenario = &st->scenario, .override_seed = true, .seed = st->seed};
    memcpy(config.start_tick, st->start_tick, sizeof(config.start_tick));
    body_sync_error_t error;
    body_sync_stand_t *ref = create_stand(&config, true, &error);
    if (!ref) {
        return;
    }
    while (body_sync_stand_tick(ref)) {
    }
    for (uint32_t b = 0; b < st->scene.body_count && b < STAND_BODIES_MAX; b++) {
        st->solo_travel[b] = travel_of(ref, &ref->ep[0], st->scene.bodies[b].name);
    }
    body_sync_stand_destroy(ref);
}

static void check_pace_now(body_sync_stand_t *st, uint32_t i, const char *label, body_sync_check_metrics_t *c);

/* `expect pace`: at every tick of the walk, its progress is at least a reference's `lag` ticks
   earlier, less the walk's arrival distance (within it a walk is done on either run). What the
   others do reaches the walker's world up to `lag` ticks late, and a body met later is met
   elsewhere on her path: a throw the host plays a round trip late can leave debris in her way
   that the same throw on time had cleared. So the walk keeps pace with one reference at least
   among the others' delays 0..lag, tried at every tick; a copy that stops her where every one of
   them gave way still fails. */
static void check_pace(body_sync_stand_t *st, uint32_t i, body_sync_check_metrics_t *c) {
    const char *label = st->scenario.expects[i].labels[0];
    if (!st->ended) {
        c->passed = false;
        c->value = -1.0;
        snprintf(c->detail, sizeof(c->detail), "%s: the run has not ended", label);
        return;
    }
    if (!st->pace_checked[i]) {
        st->pace_checked[i] = true;
        check_pace_now(st, i, label, &st->pace_check[i]);
    }
    c->passed = st->pace_check[i].passed;
    c->value = st->pace_check[i].value;
    c->limit = st->pace_check[i].limit;
    snprintf(c->detail, sizeof(c->detail), "%s", st->pace_check[i].detail);
}

static void check_pace_now(body_sync_stand_t *st, uint32_t i, const char *label, body_sync_check_metrics_t *c) {
    uint32_t lag = pace_lag_ticks(st);
    c->limit = (double)STAND_ARRIVE_M;
    c->value = -1.0;
    c->passed = false;
    int32_t index = label_index(st, label);
    if (index < 0 || st->pace_len[i] == 0) {
        snprintf(c->detail, sizeof(c->detail), "%s: the walk never started", label);
        return;
    }
    uint8_t walker = st->scenario.actions[index].player;
    bool others = false;
    for (uint32_t a = 0; a < st->scenario.action_count; a++) {
        others = others || st->scenario.actions[a].player != walker;
    }
    uint32_t last = others ? lag : 0u, worst_at = 0, at_shift = 0;
    for (uint32_t shift = 0; shift <= last && !c->passed; shift++) {
        uint32_t ref_len;
        float *ref = pace_reference(st, i, walker, shift, &ref_len);
        if (ref && ref_len > 0) {
            double value = 0.0;
            uint32_t at = 0;
            for (uint32_t k = lag; k < st->pace_len[i]; k++) {
                uint32_t r = k - lag < ref_len ? k - lag : ref_len - 1u;
                double behind = (double)ref[r] - (double)st->pace[i][k];
                if (behind > value) {
                    value = behind;
                    at = k;
                }
            }
            if (c->value < 0.0 || value < c->value) {
                c->value = value;
                worst_at = at;
                at_shift = shift;
            }
            c->passed = c->value <= c->limit;
        }
        free(ref);
    }
    if (c->value < 0.0) {
        snprintf(c->detail, sizeof(c->detail), "%s: the reference run's walk never started", label);
        return;
    }
    snprintf(c->detail, sizeof(c->detail), "%s: %.3g m behind the reference %u ticks earlier (others %u ticks late), at tick %u of the walk", label,
             c->value, lag, at_shift, worst_at);
}

static void evaluate(body_sync_stand_t *st) {
    body_sync_report_t *r = &st->report;
    memset(r, 0, sizeof(*r));
    snprintf(r->scenario, sizeof(r->scenario), "%s", st->scenario.name);
    snprintf(r->scene, sizeof(r->scene), "%s", st->scene.name);
    r->seed = st->seed;
    r->tick_hz = BODY_SYNC_TICK_HZ;
    r->rough = st->rough;
    r->ticks = st->now;
    r->rest_tick = st->rest_tick;
    stand_metrics_summarize(&st->metrics, r);
    endpoint_t *host = &st->ep[0];
    for (uint32_t g = 1; g < st->endpoints; g++) {
        body_sync_guest_metrics_t *gm = &r->guests[g - 1];
        coop_seat_stats_t stats;
        if (coop_session_seat_stats(host->session, (uint8_t)g, &stats)) {
            gm->rtt_ms = (double)stats.rtt_ms;
            gm->loss = (double)stats.loss;
        } else {
            gm->rtt_ms = gm->loss = -1.0;
        }
        body_sync_traffic_t a, b;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        body_sync_traffic(host->sync, (uint8_t)g, &a);
        guest_seam_traffic(&st->ep[g], &b);
        gm->refused = a.refused + b.refused;
        gm->stale = a.stale + b.stale;
        gm->rejected = a.rejected + b.rejected;
        gm->late_drops = late_drops_of(st, (uint8_t)g);
        gm->deferred = a.deferred + b.deferred;
        gm->stale_max_ticks = a.stale_max_ticks > b.stale_max_ticks ? a.stale_max_ticks : b.stale_max_ticks;
        gm->flush_over_limit = st->flush_over[g - 1];
        gm->packets_to_guest = a.packets_sent;
        gm->claims = st->claims_in[g];
        gm->claims_overflow = st->claims_overflow[g];
        gm->claims_repeat = st->claims_repeat[g];
        for (uint32_t i = 0; i < st->cue_count; i++) {
            gm->cues_played += st->cues[i].plays[g];
            gm->cues_expected += (st->cues[i].due >> g) & 1u;
        }
        gm->cue_echoes = st->ep[g].kept.cue_echoes;
        gm->cue_seen = st->ep[g].kept.cue_seen;
        gm->cue_refused = st->ep[g].kept.cue_refused;
        gm->cue_implausible = st->ep[g].kept.cue_implausible + st->cue_implausible[g];
        for (uint32_t i = 0; i < st->cue_count; i++) {
            gm->cues_heard += st->cues[i].id.origin != g ? st->cues[i].plays[g] : 0u;
        }
        gm->cue_lead_ticks_max = st->ep[g].kept.cue_lead_max;
        gm->cue_late_ticks_max = st->ep[g].kept.cue_late_max > st->ep[0].kept.cue_late_from[g] ? st->ep[g].kept.cue_late_max : st->ep[0].kept.cue_late_from[g];
        gm->cue_early = st->ep[g].kept.cue_early + st->ep[0].kept.cue_early_from[g];
        gm->cue_shed = st->ep[0].kept.cues_shed[g];
        gm->cue_capped = st->cue_capped[g];
        gm->claim_timeouts = b.claim_timeouts;
        gm->claims_rejected = st->claims_rejected[g];
        gm->claims_idle = st->claims_idle[g];
        gm->claim_effects = st->claim_effects[g];
        gm->claims_format = st->claims_format[g];
        gm->claims_ended = st->claims_ended[g];
    }
    r->action_count = st->scenario.action_count;
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        const body_sync_action_t *a = &st->scenario.actions[i];
        const action_track_t *t = &st->actions[i];
        body_sync_action_metrics_t *m = &r->actions[i];
        m->line = a->line;
        snprintf(m->label, sizeof(m->label), "%s", a->label);
        m->player = a->player;
        m->verb = a->verb;
        m->start_tick = t->started ? t->start_tick : UINT32_MAX;
        m->outcome = t->outcome;
        m->host_ticks = t->started ? t->host_ticks : -1;
        m->echo_ticks = t->started ? t->echo_ticks : -1;
        m->seen_ticks = t->started ? t->seen_ticks : -1;
        m->own = t->started && t->own;
        m->own_ticks = m->own ? t->own_ticks : -1;
        m->shows = t->started && t->shows;
        m->answered = t->started && t->answered;
        if (a->verb == BODY_SYNC_VERB_WAIT) {
            m->host_ticks = m->echo_ticks = m->seen_ticks = -1;
        }
    }
    r->sessions_closed = st->metrics.closed_count;
    r->check_count = st->scenario.expect_count;
    r->passed = true;
    for (uint32_t i = 0; i < st->scenario.expect_count; i++) {
        const body_sync_expect_t *x = &st->scenario.expects[i];
        body_sync_check_metrics_t *c = &r->checks[i];
        c->line = x->line;
        c->kind = x->kind;
        switch (x->kind) {
        case BODY_SYNC_EXPECT_FINITE:
        case BODY_SYNC_EXPECT_ONE_OWNER:
        case BODY_SYNC_EXPECT_AT_REST:
        case BODY_SYNC_EXPECT_NOT_FROZEN:
        case BODY_SYNC_EXPECT_RARE:
        case BODY_SYNC_EXPECT_EFFECTS_ONCE:
            break; /* the parser never writes these: they follow every scenario's own checks */
        case BODY_SYNC_EXPECT_CUES_ONCE:
            check_cues(st, c);
            break;
        case BODY_SYNC_EXPECT_RESULT: {
            int32_t index = label_index(st, x->labels[0]);
            body_sync_outcome_t got = index >= 0 ? st->actions[index].outcome : BODY_SYNC_OUTCOME_PENDING;
            c->passed = got == x->outcome;
            c->value = (double)got;
            c->limit = (double)x->outcome;
            snprintf(c->detail, sizeof(c->detail), "%s: %s, expected %s", x->labels[0], body_sync_outcome_name(got), body_sync_outcome_name(x->outcome));
            break;
        }
        case BODY_SYNC_EXPECT_ONE_OF: {
            uint32_t count = 0;
            for (uint32_t l = 0; l < x->label_count; l++) {
                int32_t index = label_index(st, x->labels[l]);
                count += index >= 0 && st->actions[index].outcome == x->outcome ? 1u : 0u;
            }
            c->passed = count == 1;
            c->value = (double)count;
            c->limit = 1.0;
            snprintf(c->detail, sizeof(c->detail), "%u of %u ended %s", count, x->label_count, body_sync_outcome_name(x->outcome));
            break;
        }
        case BODY_SYNC_EXPECT_METRIC_AT_MOST: {
            double v = 0.0;
            char why[BODY_SYNC_ERROR_TEXT_MAX];
            stand_metric_value(r, &st->metrics, x->metric, &v, why, sizeof(why));
            c->value = v;
            c->limit = x->limit;
            c->passed = x->at_least ? v >= c->limit : v <= c->limit;
            snprintf(c->detail, sizeof(c->detail), "%s%s%s", x->metric, why[0] ? ": " : "", why);
            break;
        }
        case BODY_SYNC_EXPECT_MOVED: {
            double d = travel_of(st, host, x->body);
            c->value = d;
            if (x->solo) {
                if (!st->ended) {
                    c->passed = false;
                    snprintf(c->detail, sizeof(c->detail), "%s: the run has not ended", x->body);
                    break;
                }
                if (!st->solo_ran) {
                    solo_reference(st);
                }
                double solo = st->solo_travel[body_sync_scene_find_body(&st->scene, x->body)];
                c->limit = x->at_least ? solo - x->limit : solo + x->limit;
                c->passed = d >= 0.0 && solo >= 0.0 && (x->at_least ? d >= c->limit : d <= c->limit);
                snprintf(c->detail, sizeof(c->detail), "%s moved %.3g m on the host, %.3g m solo, expected %s %.3g m", x->body, d, solo,
                         x->at_least ? ">=" : "<=", c->limit);
                break;
            }
            double of = x->of[0] ? travel_of(st, host, x->of) : 1.0;
            c->limit = x->limit * of;
            c->passed = d >= 0.0 && of >= 0.0 && (x->at_least ? d >= c->limit : d <= c->limit);
            snprintf(c->detail, sizeof(c->detail), "%s moved %.3g m on the host, expected %s %.3g m%s%s", x->body, d, x->at_least ? ">=" : "<=", c->limit,
                     x->of[0] ? ", a share of " : "", x->of);
            break;
        }
        case BODY_SYNC_EXPECT_PACE:
            check_pace(st, i, c);
            break;
        case BODY_SYNC_EXPECT_HELD:
            check_held(st, i, x, c);
            break;
        case BODY_SYNC_EXPECT_EFFECT:
            check_effect(st, x, c);
            break;
        case BODY_SYNC_EXPECT_SEAT_KEPT: {
            uint8_t g = x->endpoint;
            bool why = x->reason == BODY_SYNC_LEFT_ANY || st->seat_kept_reason[g] == x->reason;
            c->passed = st->seat_kept_left[g] && !st->seat_unkept_left[g] && st->seat_returns[g] > 0 && !st->seat_moved[g] && st->seat_taken_by[g] == 0 && why;
            c->value = (double)st->seat_returns[g];
            c->limit = 1.0;
            snprintf(c->detail, sizeof(c->detail), "g%u: seat %s at its end (%s), %u return(s)%s%s", g,
                     st->seat_kept_left[g] ? "kept" : "not kept", body_sync_left_reason_name((body_sync_left_reason_t)st->seat_kept_reason[g]),
                     st->seat_returns[g], st->seat_moved[g] ? ", a return took another seat" : "", why ? "" : ", expected another reason");
            if (st->seat_taken_by[g] != 0) {
                size_t n = strlen(c->detail);
                snprintf(c->detail + n, sizeof(c->detail) - n, ", g%u was seated in her seat %u", st->seat_taken_by[g], g);
            }
            break;
        }
        case BODY_SYNC_EXPECT_ORPHANS_TAKEN: {
            uint8_t g = x->endpoint;
            uint32_t moving = 0, flights = 0, resumed = 0;
            char first[BODY_SYNC_NAME_MAX + 8] = "";
            const endpoint_t *hostep = &st->ep[0];
            for (uint32_t slot = 0; slot < STAND_BODIES_MAX; slot++) {
                float speed, spin;
                if (!st->orphan_slot[g][slot] || !hostep->world->slots[slot].live) {
                    continue;
                }
                rest_motion(hostep, slot, &speed, &spin);
                moving += speed >= REST_SPEED || spin >= 0.5f;
                if (st->cut_flight[g][slot]) {
                    b3Vec3 at = b3Body_GetPosition(hostep->world->slots[slot].body);
                    const float from[3] = {st->orphan_pose[g][slot][0], st->orphan_pose[g][slot][1], st->orphan_pose[g][slot][2]};
                    const float now[3] = {at.x, at.y, at.z};
                    if (!first[0]) {
                        char scratch[BODY_SYNC_NAME_MAX + 8];
                        snprintf(first, sizeof(first), "%s", body_label(st, slot, scratch, sizeof(scratch)));
                    }
                    flights++;
                    resumed += stand_distance3(from, now) >= RESUME_MOVE_M;
                }
            }
            /* Derived: the host hands a seat's bodies back inside the call that reports its end
               (body_sync_seat_left), so no tick may find one still hers: 0. A body that was in
               flight when her link went silent stands where her last state left it, so the host
               must simulate it on from there: it ends somewhere else (a fall is far more than the
               margin) and at rest. */
            c->passed = (double)st->orphan_owned[g] >= (x->limit > 1.0 ? x->limit : 1.0) && st->orphan_ticks[g] == 0 && moving == 0 && flights >= 1 &&
                        resumed >= 1;
            c->value = (double)st->orphan_ticks[g];
            c->limit = 0.0;
            snprintf(c->detail, sizeof(c->detail),
                     "g%u owned %u bodies at her seat's end, %u of them in flight at her cut (%s): %u ticks still hers after it, %u resumed on the host, %u not at rest at the end",
                     g, st->orphan_owned[g], flights, first[0] ? first : "none", st->orphan_ticks[g], resumed, moving);
            break;
        }
        case BODY_SYNC_EXPECT_LEFT: {
            char who[8];
            endpoint_name(x->endpoint, who, sizeof(who));
            bool gone = st->left[x->endpoint];
            bool why = x->reason == BODY_SYNC_LEFT_ANY || st->left_reason[x->endpoint] == x->reason;
            c->passed = gone && why;
            c->value = gone ? (double)st->left_tick[x->endpoint] : -1.0;
            c->limit = 0.0;
            if (gone) {
                snprintf(c->detail, sizeof(c->detail), "%s left at tick %u (%s)%s", who, st->left_tick[x->endpoint],
                         body_sync_left_reason_name((body_sync_left_reason_t)st->left_reason[x->endpoint]), why ? "" : ", expected another reason");
            } else {
                snprintf(c->detail, sizeof(c->detail), "%s stayed", who);
            }
            break;
        }
        }
        /* The rough column judges the invariants alone: the scenario's bounds are its own column's. */
        r->passed = r->passed && (st->rough || c->passed);
    }
    judge_invariants(st, r);
}

/* ---- create and destroy ---- */

static void connect_tick(body_sync_stand_t *st) {
    net_link_sim_advance(st->sim, 1.0 / (double)BODY_SYNC_TICK_HZ);
    net_link_capture_set_time(st->capture, net_link_sim_time(st->sim));
    for (uint32_t i = 0; i < st->endpoints; i++) {
        endpoint_t *ep = &st->ep[i];
        if (ep->session && ep->active) {
            coop_session_set_time(ep->session, net_link_sim_time(st->sim));
            poll_events(st, ep);
            coop_session_end_tick(ep->session);
        }
    }
}

static bool check_scenario(const body_sync_stand_t *st, body_sync_error_t *error) {
    const body_sync_scenario_t *s = &st->scenario;
    if (strcmp(s->scene, st->scene.name) != 0) {
        error_text(error, 0, "the scenario names another scene");
        return false;
    }
    for (uint32_t i = 0; i < s->action_count; i++) {
        const body_sync_action_t *a = &s->actions[i];
        if (a->player >= st->scene.player_count) {
            error_text(error, a->line, "the scene has no spawn point for this player");
            return false;
        }
        if (a->has_target && a->target.is_body && body_sync_scene_find_body(&st->scene, a->target.body) == UINT32_MAX) {
            char text[BODY_SYNC_ERROR_TEXT_MAX];
            snprintf(text, sizeof(text), "the scene has no body '%s'", a->target.body);
            error_text(error, a->line, text);
            return false;
        }
        for (int k = 0; a->trigger == BODY_SYNC_TRIGGER_CONTACT && k < 2; k++) {
            const char *name = k ? a->trigger_body : a->trigger_agent;
            if (body_sync_scene_find_body(&st->scene, name) == UINT32_MAX) {
                char text[BODY_SYNC_ERROR_TEXT_MAX];
                snprintf(text, sizeof(text), "the scene has no body '%s'", name);
                error_text(error, a->line, text);
                return false;
            }
        }
        bool by_host = a->verb == BODY_SYNC_VERB_RECALL || a->verb == BODY_SYNC_VERB_REMOVE;
        if (by_host && st->scene.bodies[body_sync_scene_find_body(&st->scene, a->target.body)].motion == BODY_SYNC_MOTION_STATIC) {
            error_text(error, a->line, "a static body is never bound: the host can recall or remove only one that moves");
            return false;
        }
        for (int k = 0; a->has_home && k < 3; k++) {
            if (!(a->home[k] > st->scene.bounds_min[k] && a->home[k] < st->scene.bounds_max[k])) {
                error_text(error, a->line, "this point is outside the scene's bounds");
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < s->expect_count; i++) {
        const body_sync_expect_t *x = &s->expects[i];
        if ((x->kind == BODY_SYNC_EXPECT_MOVED || x->kind == BODY_SYNC_EXPECT_EFFECT || x->kind == BODY_SYNC_EXPECT_HELD) &&
            (body_sync_scene_find_body(&st->scene, x->body) == UINT32_MAX || (x->of[0] && body_sync_scene_find_body(&st->scene, x->of) == UINT32_MAX))) {
            char text[BODY_SYNC_ERROR_TEXT_MAX];
            snprintf(text, sizeof(text), "the scene has no body '%s'", body_sync_scene_find_body(&st->scene, x->body) == UINT32_MAX ? x->body : x->of);
            error_text(error, x->line, text);
            return false;
        }
    }
    return true;
}

bool body_sync_stand_net_stats(const body_sync_stand_t *st, uint32_t endpoint, struct coop_session_stats *session, body_sync_stats_t *sync,
                               double *time_s) {
    if (!st || endpoint >= st->endpoints || !st->ep[endpoint].session || !st->ep[endpoint].active) {
        return false;
    }
    const endpoint_t *ep = &st->ep[endpoint];
    if (session) {
        coop_session_stats(ep->session, session);
        if (ep->paced) {
            coop_pace_annotate(&ep->pace, session);
        }
    }
    if (sync) {
        body_sync_stats(ep->sync, sync);
    }
    if (time_s) {
        *time_s = net_link_sim_time(st->sim);
    }
    return true;
}

void body_sync_stand_destroy(body_sync_stand_t *st) {
    if (!st) {
        return;
    }
    for (uint32_t i = st->endpoints; i-- > 0;) {
        endpoint_free(&st->ep[i]);
    }
    net_link_sim_destroy(st->sim);
    for (uint32_t i = 0; i < BODY_SYNC_SCENARIO_EXPECTS_MAX; i++) {
        free(st->pace[i]);
    }
    free(st);
}

static void endpoint_free(endpoint_t *ep) {
    coop_session_destroy(ep->session);
    if (ep->link) {
        net_link_destroy(ep->link);
    }
    body_sync_destroy(ep->sync);
    free(ep->rings);
    free(ep->drawn_rings);
    free(ep->drawn_turns);
    if (ep->world) {
        stand_world_destroy(ep->world);
        free(ep->world);
    }
}

/* The endpoint's world from the scene and its seam. `bind`: every body under its spawn owner and
   number 0, as at the start; a late joiner binds from the host's table instead. */
static bool endpoint_build(body_sync_stand_t *st, endpoint_t *ep, bool bind, body_sync_error_t *error) {
    uint32_t i = ep->index;
    bool local = st->local;
    ep->rate_mhz = st->scenario.rate_mhz[i];
    ep->world = calloc(1, sizeof(*ep->world));
    ep->rings = calloc(STAND_BODIES_MAX, sizeof(*ep->rings));
    ep->drawn_rings = calloc(STAND_BODIES_MAX, sizeof(*ep->drawn_rings));
    ep->drawn_turns = calloc((size_t)STAND_BODIES_MAX * RING_TICKS, sizeof(*ep->drawn_turns));
    if (!ep->world || !ep->rings || !stand_world_build(ep->world, &st->scene, 1u + st->scenario.guests, error)) {
        if (error && !error->text[0]) {
            error_text(error, 0, "out of memory");
        }
        return false;
    }
    body_sync_config_t sc = seam_config(st, ep->world->world, (uint8_t)i);
    ep->sync = body_sync_create(&sc);
    ep->timeouts_matched = 0; /* a new seam counts its timeouts anew */
    if (!ep->sync || !body_sync_cues_init(&ep->cues, (uint8_t)i, st->endpoints, BODY_SYNC_TICK_HZ)) {
        error_text(error, 0, "the seam refused its config");
        return false;
    }
    for (uint32_t slot = 0; bind && slot < STAND_BODIES_MAX; slot++) {
        stand_slot_t *s = &ep->world->slots[slot];
        if (!s->live || s->desc.motion == BODY_SYNC_MOTION_STATIC) {
            continue;
        }
        body_sync_bind_t b = {
            .body = s->body,
            .body_class = s->character ? BODY_SYNC_CLASS_CHARACTER : (s->desc.flags & BODY_SYNC_BODY_HEAVY) ? BODY_SYNC_CLASS_HEAVY : BODY_SYNC_CLASS_LIGHT,
            .authority = s->character && !local ? s->player : BODY_SYNC_SEAT_HOST,
        };
        body_sync_bind(ep->sync, stand_world_id(ep->world, slot), &b);
    }
    stand_character_init(&ep->character, ep->world, (uint8_t)i);
    for (uint32_t p = 1; local && p <= st->scenario.guests; p++) {
        stand_character_init(&ep->others[p - 1u], ep->world, (uint8_t)p);
    }
    ep->built = bind;
    return true;
}

/* The stand's build with the seam's config key folded in, as a game folds it into its own. */
static uint64_t stand_build_key(const body_sync_stand_t *st) {
    body_sync_config_t sc = seam_config(st, b3_nullWorldId, 0);
    return 0xB0D75A11C0DEull ^ body_sync_config_key(&sc);
}

static coop_session_t *guest_session(body_sync_stand_t *st, endpoint_t *ep, uint32_t tick) {
    coop_session_config_t gc = {.link = ep->link, .build_key = stand_build_key(st), .player_key = ep->index, .world_key = st->scene.name,
                                .world_key_size = (uint32_t)strlen(st->scene.name), .tick = tick, .baseline_max = BODY_SYNC_TABLE_MAX,
                                .record_hold_max = RECORD_HOLD_MAX};
    return ep->link ? coop_session_join(&gc) : NULL;
}

/* A guest whose first leave or join in the scenario is a join is away from the start, unless a
   stall or deafness of hers comes first: that join is her return after the host closed her. */
static bool away_at_start(const body_sync_stand_t *st, uint32_t g) {
    for (uint32_t i = 0; i < st->scenario.net_count; i++) {
        const body_sync_net_event_t *e = &st->scenario.net[i];
        if (e->endpoint == g && (e->kind == BODY_SYNC_NET_STALL || e->kind == BODY_SYNC_NET_DEAF)) {
            return false;
        }
        if (e->endpoint == g && (e->kind == BODY_SYNC_NET_JOIN || e->kind == BODY_SYNC_NET_LEAVE)) {
            return e->kind == BODY_SYNC_NET_JOIN;
        }
    }
    return false;
}

static body_sync_stand_t *create_stand(const body_sync_stand_config_t *config, bool local, body_sync_error_t *error) {
    if (error) {
        memset(error, 0, sizeof(*error));
    }
    if (!config || !config->scene || !config->scenario) {
        error_text(error, 0, "no scene or no scenario");
        return NULL;
    }
    if (!body_sync_scene_validate(config->scene, error)) {
        return NULL;
    }
    body_sync_stand_t *st = calloc(1, sizeof(*st));
    if (!st) {
        error_text(error, 0, "out of memory");
        return NULL;
    }
    st->scene = *config->scene;
    st->scenario = *config->scenario;
    st->series = config->series;
    st->capture = config->capture;
    st->seed = config->override_seed ? config->seed : st->scenario.seed;
    st->rough = config->rough_net && !local;
    memcpy(st->start_tick, config->start_tick, sizeof(st->start_tick));
    st->local = local;
    st->endpoints = local ? 1u : 1u + st->scenario.guests;
    st->rest_tick = UINT32_MAX;
    st->limits = stand_limits_of(&st->scene);
    if (!check_scenario(st, error)) {
        free(st);
        return NULL;
    }
    stand_rng_seed(&st->rng, st->seed);
    stand_schedule_init(&st->schedule, &st->scenario);
    stand_metrics_reset(&st->metrics, st->scenario.guests);
    for (uint32_t i = 0; i < st->scenario.action_count; i++) {
        st->actions[i].host_ticks = st->actions[i].echo_ticks = st->actions[i].seen_ticks = st->actions[i].own_ticks = -1;
    }
    for (uint32_t i = 0; i < st->scenario.expect_count; i++) {
        if (st->scenario.expects[i].kind == BODY_SYNC_EXPECT_PACE && !(st->pace[i] = calloc(BODY_SYNC_STAND_TICKS_MAX, sizeof(float)))) {
            error_text(error, 0, "out of memory");
            body_sync_stand_destroy(st);
            return NULL;
        }
    }
    uint32_t places = st->scenario.guests > 0 ? st->scenario.guests : 1u;
    net_link_sim_config_t sim = {.seed = st->seed, .max_guests = places, .lanes = coop_session_lanes()};
    st->sim = net_link_sim_create(&sim);
    if (!st->sim) {
        error_text(error, 0, "the network simulator refused its config");
        body_sync_stand_destroy(st);
        return NULL;
    }
    for (uint32_t i = 0; i < st->endpoints; i++) {
        endpoint_t *ep = &st->ep[i];
        ep->index = (uint8_t)i;
        if (!endpoint_build(st, ep, true, error)) {
            body_sync_stand_destroy(st);
            return NULL;
        }
    }
    endpoint_t *host = &st->ep[0];
    host->link = net_link_sim_host(st->sim, 1, places);
    if (host->link && st->capture) {
        net_link_capture_attach(host->link, st->capture, 0);
        net_link_capture_set_time(st->capture, net_link_sim_time(st->sim));
    }
    coop_session_config_t hc = {.link = host->link, .seats = st->endpoints, .build_key = stand_build_key(st), .world_key = st->scene.name,
                                .world_key_size = (uint32_t)strlen(st->scene.name), .tick_hz = BODY_SYNC_TICK_HZ,
                                .tick = st->start_tick[0], .baseline_max = BODY_SYNC_TABLE_MAX,
                                .keep_seats = true};
    host->session = host->link ? coop_session_host(&hc) : NULL;
    if (!host->session) {
        error_text(error, 0, "the host's session did not start");
        body_sync_stand_destroy(st);
        return NULL;
    }
    host->active = true;
    st->sessions[0] = 1;
    for (uint32_t g = 1; g < st->endpoints; g++) {
        endpoint_t *ep = &st->ep[g];
        if (away_at_start(st, g)) {
            st->left[g] = true;
            st->left_reason[g] = BODY_SYNC_LEFT_OTHER;
            continue;
        }
        ep->link = net_link_sim_guest(st->sim, 100u + g);
        if (ep->link && st->capture) {
            net_link_capture_attach(ep->link, st->capture, (uint8_t)g);
        }
        ep->session = guest_session(st, ep, st->start_tick[g]);
        st->sessions[g] = 1;
        if (!ep->session) {
            error_text(error, 0, "a guest's session did not start");
            body_sync_stand_destroy(st);
            return NULL;
        }
        ep->active = true;
        uint32_t waited = 0;
        while (coop_session_seat(ep->session) == COOP_SEAT_NONE && ep->active && waited++ < CONNECT_TICKS_MAX) {
            connect_tick(st);
        }
        if (coop_session_seat(ep->session) != g) {
            error_text(error, 0, "a guest was not seated in its own seat in time");
            body_sync_stand_destroy(st);
            return NULL;
        }
    }
    /* Let the last welcome's seat notices reach everyone before tick 0. */
    for (int i = 0; i < 30; i++) {
        connect_tick(st);
    }
    /* The rough path starts once everyone is seated: joining is the clean column's business. */
    if (st->rough) {
        st->one_way_max_ms = fmaxf(st->one_way_max_ms, ROUGH_DELAY_MS + ROUGH_REORDER_MS);
        for (uint32_t g = 1; g < st->endpoints; g++) {
            apply_conditions(st, (uint8_t)g);
        }
    }
    st->metrics.closed_count = 0;
    for (uint32_t i = 0; i < st->endpoints; i++) {
        rebuild_view(&st->ep[i]);
    }
    return st;
}

body_sync_stand_t *body_sync_stand_create(const body_sync_stand_config_t *config, body_sync_error_t *error) {
    return create_stand(config, false, error);
}

/* ---- the public reads ---- */

const body_sync_report_t *body_sync_stand_run(body_sync_stand_t *st) {
    while (body_sync_stand_tick(st)) {
    }
    return body_sync_stand_report(st);
}

const body_sync_report_t *body_sync_stand_report(body_sync_stand_t *st) {
    evaluate(st);
    return &st->report;
}

uint32_t body_sync_stand_now(const body_sync_stand_t *st) { return st ? st->now : 0; }

uint32_t body_sync_stand_endpoint_count(const body_sync_stand_t *st) { return st ? st->endpoints : 0; }

uint64_t body_sync_stand_world_hash(const body_sync_stand_t *st, uint32_t endpoint) {
    return st && endpoint < st->endpoints && st->ep[endpoint].built ? stand_world_hash(st->ep[endpoint].world) : 0;
}

uint32_t body_sync_stand_body_count(const body_sync_stand_t *st, uint32_t endpoint) {
    return st && endpoint < st->endpoints ? st->ep[endpoint].view_count : 0;
}

bool body_sync_stand_body(const body_sync_stand_t *st, uint32_t endpoint, uint32_t index, body_sync_body_view_t *out) {
    if (!st || endpoint >= st->endpoints || index >= st->ep[endpoint].view_count || !out) {
        return false;
    }
    const endpoint_t *ep = &st->ep[endpoint];
    uint32_t slot = ep->view[index];
    const stand_slot_t *s = &ep->world->slots[slot];
    if (!s->live) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    body_sync_id_t id = stand_world_id(ep->world, slot);
    out->id = id;
    out->name = slot < st->scene.body_count || s->character ? s->desc.name : "";
    out->shape = s->desc.shape;
    memcpy(out->size, s->desc.size, sizeof(out->size));
    drawn_pose(ep, slot, out->position, out->rotation);
    out->model_tag = s->desc.model_tag;
    out->role = s->desc.role;
    out->player = s->character ? s->player : BODY_SYNC_PLAYERS_MAX;
    out->authority = BODY_SYNC_SEAT_HOST;
    if (s->desc.motion == BODY_SYNC_MOTION_STATIC) {
        out->flags |= BODY_SYNC_VIEW_STATIC;
    }
    if (s->character) {
        out->flags |= BODY_SYNC_VIEW_CHARACTER;
    }
    body_sync_authority_t a;
    if (body_sync_authority(ep->sync, id, &a)) {
        out->authority = a.seat;
        out->flags |= body_sync_is_local(ep->sync, id) ? 0u : BODY_SYNC_VIEW_COPY;
        out->flags |= a.holder != BODY_SYNC_ID_NONE ? BODY_SYNC_VIEW_HELD : 0u;
        out->flags |= a.hold == BODY_SYNC_HOLD_UNTIL_SETTLED ? BODY_SYNC_VIEW_FLYING : 0u;
    }
    if (!b3Body_IsAwake(s->body)) {
        out->flags |= BODY_SYNC_VIEW_ASLEEP;
    }
    if (s->knocked) {
        out->flags |= BODY_SYNC_VIEW_KNOCKED;
    }
    if (s->character) {
        /* Before its owner's first record a copy has no activity yet: it stands. */
        uint8_t activity = 0;
        body_sync_data(ep->sync, id, &activity, 1);
        out->activity = activity >= BODY_SYNC_ACTIVITY_IDLE && activity <= BODY_SYNC_ACTIVITY_PUNCH ? (body_sync_activity_t)activity
                                                                                                    : BODY_SYNC_ACTIVITY_IDLE;
    }
    return true;
}

bool body_sync_stand_write_json(body_sync_stand_t *st, char *buffer, size_t capacity, size_t *size) {
    evaluate(st);
    return stand_json_write(&st->report, &st->metrics, st->series, buffer, capacity, size);
}

bool body_sync_stand_save_json(body_sync_stand_t *st, const char *path, body_sync_error_t *error) {
    size_t size = 0;
    body_sync_stand_write_json(st, NULL, 0, &size);
    char *text = malloc(size + 1);
    if (!text || !body_sync_stand_write_json(st, text, size + 1, &size)) {
        free(text);
        error_text(error, 0, "out of memory for the metrics");
        return false;
    }
    FILE *file = path ? fopen(path, "wb") : NULL;
    bool ok = file && fwrite(text, 1, size, file) == size;
    if (file) {
        ok = fclose(file) == 0 && ok;
    }
    free(text);
    if (!ok) {
        error_text(error, 0, "cannot write the metrics file");
    }
    return ok;
}

/* ---- test access (stand_testing.h) ---- */

stand_world_t *stand_testing_world(body_sync_stand_t *st, uint32_t endpoint) {
    return st && endpoint < st->endpoints ? st->ep[endpoint].world : NULL;
}

body_sync_t *stand_testing_sync(body_sync_stand_t *st, uint32_t endpoint) {
    return st && endpoint < st->endpoints ? st->ep[endpoint].sync : NULL;
}

uint32_t stand_testing_tick(body_sync_stand_t *st, uint32_t endpoint) {
    return st && endpoint < st->endpoints ? coop_session_tick(st->ep[endpoint].session) : 0u;
}

uint32_t stand_testing_flood(body_sync_stand_t *st, uint8_t seat, stand_record_type_t type, uint32_t count) {
    endpoint_t *host = &st->ep[0];
    uint32_t taken = 0;
    for (uint32_t k = 0; k < count && seat > 0 && seat < st->endpoints; k++) {
        stand_record_t r = {.type = type, .target = body_sync_id_make(STAND_BODIES_MAX - 1u, 1u), .cue_origin = BODY_SYNC_SEAT_HOST,
                            .cue = (uint16_t)(1u + (host->cues.made.sequence + k) % 65535u), .cue_kind = STAND_CUE_HIT};
        taken += queue_record(st, host, seat, &r) ? 1u : 0u;
    }
    return taken;
}

uint32_t stand_testing_records_in(const body_sync_stand_t *st, uint32_t endpoint, stand_record_type_t type) {
    return endpoint < st->endpoints && (uint32_t)type <= STAND_REC_CUE ? st->ep[endpoint].kept.records_in[type] : 0u;
}

void stand_testing_cue_in(body_sync_stand_t *st, uint32_t endpoint, uint8_t origin, uint16_t sequence, uint32_t tick) {
    if (endpoint > 0 && endpoint < st->endpoints) {
        stand_record_t r = {.type = STAND_REC_CUE, .target = body_sync_id_make(0, 1), .cue_origin = origin, .cue = sequence, .tick = tick,
                            .cue_kind = STAND_CUE_HIT};
        stand_record_in(st, &st->ep[endpoint], BODY_SYNC_SEAT_HOST, &r);
    }
}

void stand_testing_cues_reset(body_sync_stand_t *st, uint32_t endpoint, uint8_t seat) {
    if (endpoint < st->endpoints) {
        cue_seat_reset(st, &st->ep[endpoint], seat);
    }
}

uint32_t stand_testing_held(const body_sync_stand_t *st, uint32_t endpoint, uint8_t origin, uint16_t sequence) {
    if (endpoint >= st->endpoints) {
        return 0;
    }
    const body_sync_cue_held_t *held;
    uint32_t count = body_sync_cues_held(&st->ep[endpoint].cues, origin, &held), n = 0;
    for (uint32_t i = 0; i < count; i++) {
        n += sequence == 0 || held[i].id.sequence == sequence ? 1u : 0u;
    }
    return n;
}

uint32_t stand_testing_cue_early(const body_sync_stand_t *st, uint32_t endpoint, uint8_t origin) {
    return endpoint < st->endpoints && origin < BODY_SYNC_ENDPOINTS_MAX ? st->ep[endpoint].kept.cue_early_from[origin] : 0u;
}

void stand_testing_drop_copy(body_sync_stand_t *st, uint32_t endpoint, uint8_t player) {
    if (endpoint < st->endpoints && player != endpoint) {
        endpoint_t *ep = &st->ep[endpoint];
        body_sync_id_t id = stand_world_id(ep->world, character_slot(st, player));
        if (id) {
            body_sync_unbind(ep->sync, id);
            stand_world_remove(ep->world, id);
        }
    }
}

uint32_t stand_testing_records_lost(const body_sync_stand_t *st, uint32_t endpoint) {
    return endpoint < st->endpoints ? st->ep[endpoint].kept.records_lost : 0u;
}

uint16_t stand_testing_cue(body_sync_stand_t *st, uint8_t seat) {
    body_sync_cue_id_t id = {0};
    if (seat < st->endpoints) {
        cue_make(st, &st->ep[seat], coop_session_tick(st->ep[seat].session), &id);
    }
    return id.sequence;
}

bool stand_testing_record_stamped(body_sync_stand_t *st, uint8_t seat, uint32_t stamp, const uint8_t *data, uint32_t size) {
    if (!st || seat == BODY_SYNC_SEAT_HOST || seat >= st->endpoints || size < 1 || data[0] != STAND_FAMILY_STAND) {
        return false;
    }
    return stand_bytes_in(st, &st->ep[0], seat, stamp, data + 1, size - 1);
}

bool stand_testing_record(body_sync_stand_t *st, uint8_t seat, const uint8_t *data, uint32_t size) {
    return st && seat < st->endpoints && stand_testing_record_stamped(st, seat, coop_session_tick(st->ep[seat].session), data, size);
}

uint32_t stand_testing_cue_implausible(const body_sync_stand_t *st, uint32_t endpoint) {
    return st && endpoint < st->endpoints ? st->ep[endpoint].kept.cue_implausible : 0u;
}

