#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync.h"
#include "body_sync_plant.h"
#include "body_sync_core.h"
#include "sync_authority.h"
#include "sync_codec.h"
#include "sync_masks.h"
#include "sync_playback.h"
#include "sync_policy.h"
#include "sync_receiver.h"
#include "sync_sender.h"
#include "sync_soft.h"

#include "box3d/constants.h"

/* The real seam: the Box3D shell around the parts. It reads bodies into the sender's inputs,
   decodes packets into the receiver and the playback buffer, and moves bodies as they say. Who
   gets which record, whose poses count, when a hold settles, how a copy is held, where it is
   at playback time, how fast it may be driven and what the eye sees of a jump are the parts'
   decisions; what is left here is reading and writing Box3D and the contact test. */

enum { BODY_SLOTS_HASH = 4 * BODY_SYNC_BODIES_MAX };

/* How far a point of a body set on its rest pose may settle off it and still rest there: its
   solver moves a pose set on the sim grid toward where its contacts balance, by up to a cell's
   diagonal; further is motion. A turn counts by how far it moves the body's corners
   (settled_near): a bound on the angle alone, a quiet body's creep in a tick (0.00027 rad), lay
   under the solver's own settling of a pose so set (up to 0.001 rad a tick), so a resting body's
   rest ended, and a host's copy was set back, on the solver's noise. */
#define REST_HOLD_DRIFT_M (1.7320508f * SYNC_SIM_POSITION_STEP)

typedef struct entry {
    b3BodyId body;
    body_sync_class_t body_class;
    b3MotionLocks bound_locks; /* restored when a copy turns local with no state received */
    bool copy_mode;
    bool placed; /* placed as a copy since it became one: until then its first pose is a placement */
    bool shown;  /* it has a drawn pose: a placement goes to the render offset instead of jumping */
    /* At a take from a copy: the newest snapshot then, and whether the take is still an
       optimistic claim. Back as a copy once the take was confirmed (granted, then moved on),
       those snapshots are stale: this side simulated on. Back while the claim still waited (it
       was refused, withdrawn, or a forced move overtook it), they are still the owner's. */
    bool took;
    bool took_pending;
    bool took_any;
    uint32_t took_tick;
    sync_masks_t masks;
    sync_offset_t offset;
    /* The second layer: light enough for it (class LIGHT, mass at most light_mass_max), held
       soft now, and what the last step did to it. */
    bool light;
    bool soft;
    bool soft_hit;
    bool soft_paused; /* its pull waited at the last apply (sync_soft_out_t.paused) */
    bool owner_flying;
    /* A flight's velocity as last driven less its owner's as played then: the correction it
       carries while it coasts, which no contact of the host's and no take-back may keep. */
    float carried_fix[3];
    float press_err; /* the dynamic hold's error at the last apply, m */
    bool waited;        /* playback waited at its newest snapshot last tick... */
    uint32_t waited_at; /* ...this one, by its tick */
    bool owner_rests; /* its owner rests at playback time (sync_soft_owner_rests), as of the last apply */
    sync_soft_still_t owner_still;
    bool rest_held;       /* driven in the rest hold this tick */
    bool pushed;          /* a body of this side's pushed it in the last step */
    bool leaned;          /* ...or only leaned on it (a contact that acted, closing slower) */
    bool returned_leaned; /* returned while a body this side owns leaned on it: kept dynamic until none does */
    bool pinned;          /* held by pin(): dynamic, every axis locked, no mass */
    b3MassData pin_mass;  /* its mass data before the pin, given back by unpin()... */
    uint8_t pin_locks;    /* ...with the locks it had then, as one state */
    float step_v[3], step_w[3]; /* its velocities as the last apply left them: the step's start */
    bool layer;           /* a layer copy now: it keeps the character bits */
    uint32_t marked;      /* tick + 1 a moving body of this side's last came within reach */
    uint32_t met;         /* tick + 1 a moving body of this side's last came within a step of it */
    uint32_t marked_own;  /* ...and one this side simulates itself, not a copy nor the walk */
    sync_soft_t soft_state;
    /* Authority follows interaction: its stillness, the tick of its last agent contact, and a
       guest's claim of it, which goes on from the pose this side shows. */
    sync_policy_still_t still;
    bool quiet;
    uint32_t agent_tick;
    uint32_t flight_ticks; /* collects in a row this side has flown it (a hold until settled) */
    bool keep_own;
    uint16_t place_wait; /* ticks a placement has waited on a body this side simulates, from its first */
    uint32_t clear_tick; /* the last apply that found clear_at clear of this side's bodies, 0 none */
    float clear_at[7];   /* that pose: position, rotation */
    float local_at[7];   /* a body this side simulates: its pose at the last apply */
    bool returned_at_rest; /* released at a rest pose the host acknowledged, nothing played since */
    bool returned_pressed; /* released under this side's own press (sync_policy_take_in_t), still pressed */
    /* A lost take's hand-back (body_sync_lost_take): how many, the latest one's drawn distance to
       the winner's pose, and whether the drawn pose still glides off it. */
    uint32_t lost_count;
    float lost_hand_back;
    bool lost_glide;
    /* Host: it moved from one guest to another while a copy here; its new owner's first pose is a
       placement the render offset glides (host_handover). */
    bool handover;
    /* The body that last carried it, as this side knows it, and the filter that keeps a throw off
       its thrower until it has cleared her (release_filters). */
    body_sync_id_t carrier;
    b3JointId release_filter;
    uint32_t release_end;
    float owner_speed; /* m/s, its owner's at the playback pose, as of the last apply as a copy */
    /* Host: where its own world had it when a guest's take was judged, and the take's stamp: the
       target a claim of that guest's contact names, before the take moved it. */
    /* A local body's pose its sleep is measured from: the last read awake, or the last move (body_rests). */
    bool sleep_anchored;
    float sleep_at[3], sleep_turn[4];
    /* A local body that goes out at rest is set on the pose its rest record decodes to
       (hold_own_rest): in that rest now, whether it still stands on that pose, the pose (position,
       rotation) and the collect its episode began: the stamp its rest records carry. */
    bool rest_own;
    bool rest_known;
    float rest_at[7];
    uint32_t rest_since;
    /* Host: the ownership number the newest state received of a guest's body was taken under, and
       the rest episode it last confirmed to her: number, her stamp, the pose as she sent it. */
    uint16_t in_number;
    bool confirmed;
    bool rest_set; /* set on its owner's rest pose since that rest began */
    uint16_t confirmed_number;
    uint32_t confirmed_stamp;
    float confirmed_at[7];
    /* The last correction that set it on a pose (a copy's settle or hold step, a local body set on
       its rest pose): the step it acts in and the speed the move would have had as a sweep. */
    uint32_t corrected_step;
    float corrected_speed;
    /* A body this side simulates set going by a correction (note_shoves): moving no faster than
       shove_speed, its motion is that correction's, never an action of this side's. */
    bool shoved;
    float shove_speed;
    float collect_speed; /* its motion_speed at the last collect: still, or moving on its own */
    /* It rested since an agent last set it going (agent_tick): its motion since is nobody's action. */
    bool rested;
} entry_t;

/* The light copies one apply marks (mark_reached), and the walk through their contacts. */
typedef struct marking {
    struct body_sync *s;
    uint16_t queue[BODY_SYNC_BODIES_MAX];
    uint32_t count;
    bool whole; /* a mover of this side's own or a copy in flight: the touched heap wakes whole */
    bool own;   /* the mover marking now is one this side simulates (entry_t.marked_own) */
} marking_t;

#define MOVERS_MAX 64

struct body_sync {
    body_sync_config_t config;
    bool plant_transform_sleep; /* body_sync_plant_transform_sleep */
    bool plant_end_grace_zero;  /* body_sync_plant_end_grace_zero */
    bool plant_copy_catch_up;   /* body_sync_plant_copy_catch_up */
    bool plant_waiting_drive;   /* body_sync_plant_waiting_drive */
    bool plant_resume_newest;   /* body_sync_plant_resume_newest */
    bool plant_flight_catch_up; /* body_sync_plant_flight_catch_up */
    bool plant_frozen_drive;    /* body_sync_plant_frozen_drive */
    bool plant_offset_holds;    /* body_sync_plant_offset_holds */
    bool plant_adopt_type;      /* body_sync_plant_adopt_received_type */
    bool plant_offset_uncapped; /* body_sync_plant_offset_uncapped: the law's, reset at destroy */
    bool plant_place_in_agent;  /* body_sync_plant_place_in_agent */
    bool plant_take_unbaked;    /* body_sync_plant_take_unbaked */
    bool plant_bake_unchecked;  /* body_sync_plant_bake_unchecked */
    bool plant_rest_unconfirmed;  /* body_sync_plant_rest_unconfirmed */
    bool plant_rest_dead_zone;    /* body_sync_plant_rest_dead_zone */
    bool plant_rest_unquantized;  /* body_sync_plant_rest_unquantized */
    bool plant_hold_sweep;        /* body_sync_plant_hold_sweep */
    bool plant_hold_kinematic;    /* body_sync_plant_hold_kinematic */
    bool plant_return_drops_lean; /* body_sync_plant_return_drops_lean */
    bool plant_rest_replaced;     /* body_sync_plant_rest_replaced */
    bool plant_agent_pressed;     /* body_sync_plant_agent_pressed */
    bool plant_correction_takes;  /* body_sync_plant_correction_takes */
    bool plant_rest_out_of_box;   /* body_sync_plant_rest_out_of_box */
    bool plant_release_drifted;   /* body_sync_plant_release_drifted */
    bool plant_return_placed;     /* body_sync_plant_return_placed */
    bool plant_shove_forgotten;   /* body_sync_plant_shove_forgotten */
    bool plant_shove_kept_on_agents; /* body_sync_plant_shove_kept_on_agents */
    bool plant_rest_held_on_flights; /* body_sync_plant_rest_held_on_flights */
    marking_t marking;
    float dt;
    uint32_t now; /* the last apply's or collect's tick */
    uint32_t applies; /* body_sync_apply calls so far: the rest hold's steps are dated by it */
    sync_codec_t codec;
    sync_authority_t authority;
    sync_sender_t sender;
    sync_receiver_t receiver;
    sync_playback_t playback;
    entry_t entries[BODY_SYNC_BODIES_MAX];
    bool joined[BODY_SYNC_SEATS_MAX];
    body_sync_traffic_t traffic[BODY_SYNC_SEATS_MAX];
    /* Placements of a shown copy: the census's jumps. */
    uint64_t jumps;
    double jump_sum_m;
    float jump_max_m;
    sync_body_input_t inputs[BODY_SYNC_BODIES_MAX];
    uint8_t send_to[BODY_SYNC_BODIES_MAX];
    sync_record_t scratch[BODY_SYNC_BODIES_MAX];
    char error[128];
    /* The bodies this side simulates that moved since the last apply (gather_movers): a pose found
       clear of them before stays clear (lands_inside_held). Past MOVERS_MAX none is trusted. */
    b3AABB movers[MOVERS_MAX];
    uint32_t mover_count;
    bool movers_over;
    /* A bound body's slot by its Box3D index, to tell a contact with a body this side simulates:
       open addressing, BODY_SLOTS_HASH entries for at most BODY_SYNC_BODIES_MAX bodies. */
    int32_t hash_index[BODY_SLOTS_HASH];
    uint16_t hash_slot[BODY_SLOTS_HASH];
};

const char *body_sync_implementation(void) { return "real 0.8.0"; }

const char *body_sync_traffic_kind_name(body_sync_traffic_kind_t kind) {
    static const char *names[] = {"header", "copy", "sim", "held", "authority"};
    return (unsigned)kind < BODY_SYNC_TRAFFIC_COUNT ? names[kind] : "unknown";
}

const char *body_sync_last_error(const body_sync_t *sync) { return sync ? sync->error : ""; }

static body_sync_result_t invalid(body_sync_t *s, const char *what) {
    snprintf(s->error, sizeof(s->error), "%s", what);
    return BODY_SYNC_INVALID;
}

static bool is_host(const body_sync_t *s) { return s->config.seat == BODY_SYNC_SEAT_HOST; }
static bool seat_ok(const body_sync_t *s, uint8_t seat) { return seat < s->config.seats && seat != s->config.seat; }

static float speed_of(b3BodyId body) {
    b3Vec3 v = b3Body_GetLinearVelocity(body);
    return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
}

/* Ticks the host's copy of `seat`'s agents may trail that guest's contact: a round trip, a
   playback delay and a tick, capped (SYNC_POLICY_TAKE_SLOP_M derives it). */
static float evidence_ticks(const body_sync_t *s, uint8_t seat) {
    return sync_policy_evidence_ticks(sync_sender_round_trip(&s->sender, seat), (float)s->playback.timelines[seat].delay, s->config.tick_hz);
}

/* The boxes a contact claim is measured with: the target's, and the agent's about its position. */
static void contact_boxes(b3AABB target, b3AABB agent, b3Vec3 at, sync_contact_scene_t *scene) {
    const float t_lo[3] = {target.lowerBound.x, target.lowerBound.y, target.lowerBound.z}, t_hi[3] = {target.upperBound.x, target.upperBound.y, target.upperBound.z};
    const float a_lo[3] = {agent.lowerBound.x - at.x, agent.lowerBound.y - at.y, agent.lowerBound.z - at.z};
    const float a_hi[3] = {agent.upperBound.x - at.x, agent.upperBound.y - at.y, agent.upperBound.z - at.z};
    memcpy(scene->target_lo, t_lo, sizeof(t_lo));
    memcpy(scene->target_hi, t_hi, sizeof(t_hi));
    memcpy(scene->agent_lo, a_lo, sizeof(a_lo));
    memcpy(scene->agent_hi, a_hi, sizeof(a_hi));
}

/* Host: a take's evidence (sync_policy_grants). The claimant's agents (its characters, what it
   carries, throws or owns by interaction) on the path the host's own taken states of each show,
   the one that comes nearest within its reach; never the velocity they declare
   (sync_authority_contact_measure). The target travelled a round trip, a delay and a tick since
   the touch at most. */
static float take_gap(void *context, uint8_t seat, uint32_t slot, uint32_t tick, float *reach, float at[3]) {
    body_sync_t *s = context;
    entry_t *e = &s->entries[slot];
    *reach = 0.0f;
    if (!b3Body_IsValid(e->body)) {
        return INFINITY;
    }
    b3Vec3 here = b3Body_GetPosition(e->body);
    at[0] = here.x;
    at[1] = here.y;
    at[2] = here.z;
    b3AABB box = b3Body_ComputeAABB(e->body);
    float ticks = evidence_ticks(s, seat), best = INFINITY;
    sync_contact_scene_t scene = {.target_speed = speed_of(e->body), .tick_hz = s->config.tick_hz, .max_speed = s->config.max_speed,
                                  .contact_tick = tick, .later_points = true, .window_ticks = (uint32_t)ceilf(ticks), .target_ticks = ticks,
                                  .push_ticks = ticks};
    for (uint32_t k = 0; k < BODY_SYNC_BODIES_MAX; k++) {
        const sync_authority_body_t *a = &s->authority.bodies[k];
        const entry_t *g = &s->entries[k];
        /* The host's own hold says a take it granted at once; the owner's states say the rest
           (what it carries, a flight that went on owned by interaction). */
        bool held = a->holder != BODY_SYNC_ID_NONE || (a->has_in && a->in_holder != BODY_SYNC_ID_NONE);
        bool moving = a->hold == BODY_SYNC_HOLD_UNTIL_SETTLED || a->hold == BODY_SYNC_HOLD_UNTIL_REST ||
                      (a->has_in && (a->in_hold == BODY_SYNC_HOLD_UNTIL_SETTLED || a->in_hold == BODY_SYNC_HOLD_UNTIL_REST));
        if (k == slot || !a->bound || a->seat != seat || !b3Body_IsValid(g->body) || !(g->body_class == BODY_SYNC_CLASS_CHARACTER || held || moving)) {
            continue;
        }
        float d, r, approach;
        contact_boxes(box, b3Body_ComputeAABB(g->body), b3Body_GetPosition(g->body), &scene);
        if (sync_authority_path_measure(&s->authority, a, seat, NULL, &scene, &d, &r, &approach) && d - r < best - *reach) {
            best = d;
            *reach = r;
        }
    }
    return best;
}

void body_sync_plant_take_reach_unbounded(body_sync_t *s) { s->authority.plant_take_reach_unbounded = true; }
void body_sync_plant_evidence_grows_over_gaps(body_sync_t *s) { s->authority.plant_evidence_grows_over_gaps = true; }
void body_sync_plant_approach_from_ring(body_sync_t *s) { s->authority.plant_approach_from_ring = true; }
void body_sync_plant_evidence_age_unbounded(body_sync_t *s) { s->authority.plant_evidence_age_unbounded = true; }
void body_sync_plant_transform_sleep(body_sync_t *s) { s->plant_transform_sleep = true; }
void body_sync_plant_end_grace_zero(body_sync_t *s) { s->plant_end_grace_zero = true; }
void body_sync_plant_copy_catch_up(body_sync_t *s) { s->plant_copy_catch_up = true; }
void body_sync_plant_waiting_drive(body_sync_t *s) { s->plant_waiting_drive = true; }
void body_sync_plant_resume_newest(body_sync_t *s) { s->plant_resume_newest = true; }
void body_sync_plant_flight_catch_up(body_sync_t *s) { s->plant_flight_catch_up = true; }
void body_sync_plant_frozen_drive(body_sync_t *s) { s->plant_frozen_drive = true; }
void body_sync_plant_offset_holds(body_sync_t *s) { s->plant_offset_holds = true; }
void body_sync_plant_adopt_received_type(body_sync_t *s) { s->plant_adopt_type = true; }
void body_sync_plant_offset_uncapped(body_sync_t *s) {
    s->plant_offset_uncapped = true;
    sync_offset_plant_uncapped(true);
}
void body_sync_plant_bake_unchecked(body_sync_t *s) { s->plant_bake_unchecked = true; }
void body_sync_plant_rest_unconfirmed(body_sync_t *s) { s->plant_rest_unconfirmed = true; }
void body_sync_plant_rest_dead_zone(body_sync_t *s) { s->plant_rest_dead_zone = true; }
void body_sync_plant_rest_unquantized(body_sync_t *s) { s->plant_rest_unquantized = true; }
void body_sync_plant_hold_sweep(body_sync_t *s) { s->plant_hold_sweep = true; }
void body_sync_plant_hold_kinematic(body_sync_t *s) { s->plant_hold_kinematic = true; }
void body_sync_plant_return_drops_lean(body_sync_t *s) { s->plant_return_drops_lean = true; }
void body_sync_plant_rest_replaced(body_sync_t *s) { s->plant_rest_replaced = true; }
void body_sync_plant_agent_pressed(body_sync_t *s) { s->plant_agent_pressed = true; }
void body_sync_plant_correction_takes(body_sync_t *s) { s->plant_correction_takes = true; }
void body_sync_plant_rest_out_of_box(body_sync_t *s) { s->plant_rest_out_of_box = true; }
void body_sync_plant_release_drifted(body_sync_t *s) { s->plant_release_drifted = true; }
void body_sync_plant_return_placed(body_sync_t *s) { s->plant_return_placed = true; }
void body_sync_plant_shove_forgotten(body_sync_t *s) { s->plant_shove_forgotten = true; }
void body_sync_plant_shove_kept_on_agents(body_sync_t *s) { s->plant_shove_kept_on_agents = true; }
void body_sync_plant_rest_held_on_flights(body_sync_t *s) { s->plant_rest_held_on_flights = true; }
void body_sync_plant_place_in_agent(body_sync_t *s) { s->plant_place_in_agent = true; }
void body_sync_plant_take_unbaked(body_sync_t *s) { s->plant_take_unbaked = true; }
void body_sync_plant_recall_keeps_number(body_sync_t *s) { s->authority.plant_recall_keeps_number = true; }
void body_sync_plant_move_keeps_received(body_sync_t *s) { s->authority.plant_move_keeps_received = true; }
void body_sync_plant_agent_ring_off(body_sync_t *s) { s->authority.plant_agent_ring_off = true; }
void body_sync_plant_handover_keeps_flight(body_sync_t *s) { s->authority.plant_handover_keeps_flight = true; }
void body_sync_plant_table_drops_hold(body_sync_t *s) { s->authority.plant_table_drops_hold = true; }
void body_sync_plant_seat_left_keeps_bodies(body_sync_t *s) { s->authority.plant_seat_left_keeps_bodies = true; }

body_sync_t *body_sync_create(const body_sync_config_t *config) {
    if (!config || !b3World_IsValid(config->world) || config->seats < 1 || config->seats > BODY_SYNC_SEATS_MAX ||
        config->seat >= config->seats || config->tick_hz < 1 || config->tick_hz > 1000 || config->delay_min > 60 || config->delay_max > 60 ||
        !(config->light_mass_max >= 0.0f && config->light_mass_max <= 1e6f) || config->authority > BODY_SYNC_AUTHORITY_INTERACTION ||
        (config->authority == BODY_SYNC_AUTHORITY_INTERACTION && !(config->light_mass_max > 0.0f)) ||
        (config->delay_min && config->delay_max && config->delay_min > config->delay_max)) {
        return NULL;
    }
    sync_limits_t limits;
    memcpy(limits.bounds_min, config->bounds_min, sizeof(limits.bounds_min));
    memcpy(limits.bounds_max, config->bounds_max, sizeof(limits.bounds_max));
    limits.max_speed = config->max_speed;
    limits.max_spin = config->max_spin;
    body_sync_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    if (!sync_codec_init(&s->codec, &limits) || !sync_sender_budget_ok(&s->codec, (uint8_t)config->seats, config->state_budget)) {
        free(s);
        return NULL;
    }
    s->config = *config;
    s->dt = 1.0f / (float)config->tick_hz;
    sync_authority_init(&s->authority, config->seat, (uint8_t)config->seats, s->error, sizeof(s->error));
    s->authority.rebind_ticks = sync_policy_rebind_ticks(config->tick_hz);
    s->authority.agent_stride = sync_policy_agent_stride(config->tick_hz, SYNC_AUTHORITY_AGENT_POSES);
    s->authority.take_gap = take_gap;
    s->authority.take_context = s;
    s->authority.mode = config->authority == BODY_SYNC_AUTHORITY_INTERACTION ? SYNC_POLICY_INTERACTION : SYNC_POLICY_HOST;
    sync_sender_init(&s->sender, &s->codec, (uint8_t)config->seats, config->state_budget);
    sync_receiver_init(&s->receiver, config->tick_hz, config->max_speed);
    sync_playback_init(&s->playback, config->tick_hz, config->delay_min, config->delay_max, config->max_speed);
    for (uint32_t i = 0; i < BODY_SYNC_BODIES_MAX; i++) {
        sync_offset_clear(&s->entries[i].offset);
    }
    for (uint32_t i = 0; i < BODY_SLOTS_HASH; i++) {
        s->hash_index[i] = -1;
    }
    return s;
}

static b3MotionLocks locks_of(uint8_t bits);
static void unpin(entry_t *e, b3MotionLocks locks);

void body_sync_destroy(body_sync_t *sync) {
    if (!sync) {
        return;
    }
    if (sync->plant_offset_uncapped) {
        sync_offset_plant_uncapped(false); /* the law is the process's: the plant goes with its seam */
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &sync->entries[slot];
        if (sync->authority.bodies[slot].bound && b3Body_IsValid(e->body)) {
            sync_masks_restore(&e->masks, e->body);
            unpin(e, locks_of(e->pin_locks)); /* its own mass and locks, not the hold's */
        }
        /* The world is the caller's and outlives the seam: its filters go with it. */
        if (b3Joint_IsValid(e->release_filter)) {
            b3DestroyJoint(e->release_filter, false);
        }
    }
    free(sync);
}

/* The states received from `seat` and the clocks they played on, in the receiver and the
   playback alike: on a guest the host's seat brings every timeline, its own and those it
   relays, so its join or leave is every timeline's. */
static void forget_received(body_sync_t *s, uint8_t seat, bool keep_states) {
    for (uint8_t timeline = 0; timeline < BODY_SYNC_SEATS_MAX; timeline++) {
        if (timeline == seat || (!is_host(s) && seat == BODY_SYNC_SEAT_HOST)) {
            sync_receiver_forget_seat(&s->receiver, timeline, keep_states);
            sync_playback_forget_seat(&s->playback, timeline, keep_states);
        }
    }
}

void body_sync_seat_joined(body_sync_t *s, uint8_t seat) {
    if (!s || !seat_ok(s, seat) || (!is_host(s) && seat != BODY_SYNC_SEAT_HOST)) {
        return;
    }
    sync_authority_seat_joined(&s->authority, seat);
    sync_sender_seat(&s->sender, seat, true);
    forget_received(s, seat, false);
    s->joined[seat] = true;
}

void body_sync_seat_left(body_sync_t *s, uint8_t seat) {
    if (!s || !seat_ok(s, seat)) {
        return;
    }
    s->joined[seat] = false;
    sync_sender_seat(&s->sender, seat, false);
    forget_received(s, seat, true);
    sync_authority_seat_left(&s->authority, seat);
}

static void forget_slot(body_sync_t *s, uint32_t slot) {
    sync_sender_forget(&s->sender, (uint16_t)slot);
    sync_receiver_forget(&s->receiver, (uint16_t)slot);
    sync_playback_forget_body(&s->playback, (uint16_t)slot);
}

static uint32_t hash_of(int32_t index) { return ((uint32_t)index * 2654435761u) % BODY_SLOTS_HASH; }

static void hash_put(body_sync_t *s, b3BodyId body, uint32_t slot) {
    uint32_t h = hash_of(body.index1);
    /* An entry whose slot no longer holds that body is free again: rebinds never fill it. */
    for (uint32_t n = 0; n < BODY_SLOTS_HASH && s->hash_index[h] != -1 && s->hash_index[h] != body.index1; n++) {
        uint32_t was = s->hash_slot[h];
        if (!s->authority.bodies[was].bound || s->entries[was].body.index1 != s->hash_index[h]) {
            break;
        }
        h = (h + 1u) % BODY_SLOTS_HASH;
    }
    s->hash_index[h] = body.index1;
    s->hash_slot[h] = (uint16_t)slot;
}

/* The bound slot of a Box3D body, BODY_SYNC_BODIES_MAX when none. */
static uint32_t hash_get(const body_sync_t *s, b3BodyId body) {
    uint32_t h = hash_of(body.index1);
    for (uint32_t n = 0; n < BODY_SLOTS_HASH && s->hash_index[h] != -1; n++, h = (h + 1u) % BODY_SLOTS_HASH) {
        if (s->hash_index[h] == body.index1) {
            uint32_t slot = s->hash_slot[h];
            return s->authority.bodies[slot].bound && B3_ID_EQUALS(s->entries[slot].body, body) ? slot : BODY_SYNC_BODIES_MAX;
        }
    }
    return BODY_SYNC_BODIES_MAX;
}

/* A local body its holder let go takes the motion rule (body_sync_is_local): its base type now.
   `from_rest`: a carry its holder drove ends with no throw, so a body that turns dynamic falls
   from rest; the driver's velocity was never its own. */
static void let_go(body_sync_t *s, uint32_t slot, bool from_rest) {
    entry_t *e = &s->entries[slot];
    if (e->copy_mode || !b3Body_IsValid(e->body)) {
        return; /* one still to take over from its copy takes the rule at that resume */
    }
    bool kinematic = sync_authority_resume_kinematic(&s->authority.bodies[slot]);
    bool was_kinematic = b3Body_GetType(e->body) == b3_kinematicBody;
    b3Body_SetType(e->body, kinematic ? b3_kinematicBody : b3_dynamicBody);
    if (from_rest && was_kinematic && !kinematic) {
        b3Body_SetLinearVelocity(e->body, (b3Vec3){0.0f, 0.0f, 0.0f});
        b3Body_SetAngularVelocity(e->body, (b3Vec3){0.0f, 0.0f, 0.0f});
    }
}

bool body_sync_core_bindable(const body_sync_t *s, body_sync_id_t id, const body_sync_bind_t *bind) {
    return bind && body_sync_id_slot(id) < BODY_SYNC_BODIES_MAX && body_sync_id_generation(id) != 0 && b3Body_IsValid(bind->body) &&
           b3Body_GetType(bind->body) != b3_staticBody && bind->body_class <= BODY_SYNC_CLASS_CHARACTER && bind->authority < s->config.seats &&
           !(s->config.character_category && sync_masks_shapes(bind->body) > BODY_SYNC_SHAPES_MAX) && bind->hold <= BODY_SYNC_HOLD_UNTIL_REST &&
           sync_authority_holder_ok(&s->authority, id, bind->holder) && (bind->flags >> BODY_SYNC_FLAG_BITS) == 0;
}

body_sync_result_t body_sync_bind(body_sync_t *s, body_sync_id_t id, const body_sync_bind_t *bind) {
    uint32_t slot = body_sync_id_slot(id);
    if (!body_sync_core_bindable(s, id, bind)) {
        return invalid(s, "bind: id, body, class, authority, shape count, hold, holder or flags out of range, or a holder unbound or itself");
    }
    body_sync_result_t r = sync_authority_bind(&s->authority, id, bind->authority, bind->number);
    if (r != BODY_SYNC_OK) {
        return r;
    }
    /* Box3D gives a kinematic body no mass: read before the hold below makes it one. */
    float mass = b3Body_GetMass(bind->body);
    /* The type it is bound with is its base; a held body here is its holder's to drive. */
    sync_authority_body_t *bound = &s->authority.bodies[slot];
    sync_authority_bound_as(&s->authority, bound, (uint8_t)bind->hold, bind->holder, bind->flags, b3Body_GetType(bind->body) == b3_kinematicBody);
    if (sync_authority_local(&s->authority, bound) && sync_authority_resume_kinematic(bound)) {
        b3Body_SetType(bind->body, b3_kinematicBody);
    }
    entry_t *e = &s->entries[slot];
    memset(e, 0, sizeof(*e));
    e->body = bind->body;
    e->body_class = bind->body_class;
    e->bound_locks = b3Body_GetMotionLocks(bind->body);
    e->light = s->config.light_mass_max > 0.0f && bind->body_class == BODY_SYNC_CLASS_LIGHT && mass <= s->config.light_mass_max;
    s->authority.bodies[slot].takable = e->light;
    if (is_host(s) && bind->body_class == BODY_SYNC_CLASS_CHARACTER) {
        sync_authority_set_agent(&s->authority, id, true);
    }
    sync_offset_clear(&e->offset);
    forget_slot(s, slot);
    hash_put(s, bind->body, slot);
    return BODY_SYNC_OK;
}

body_sync_result_t body_sync_unbind(body_sync_t *s, body_sync_id_t id) {
    sync_authority_body_t *a = sync_authority_body(&s->authority, id);
    if (a) {
        entry_t *e = &s->entries[body_sync_id_slot(id)];
        if (b3Body_IsValid(e->body)) {
            sync_masks_restore(&e->masks, e->body); /* the caller gets its body back as it bound it */
            unpin(e, locks_of(e->pin_locks));
        }
        if (b3Joint_IsValid(e->release_filter)) {
            b3DestroyJoint(e->release_filter, false);
        }
    }
    uint64_t freed[SYNC_AUTHORITY_OWED_WORDS];
    body_sync_result_t r = sync_authority_unbind(&s->authority, id, freed);
    if (r == BODY_SYNC_OK) {
        forget_slot(s, body_sync_id_slot(id));
        for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
            if (freed[slot / 64] & (1ull << (slot % 64))) {
                let_go(s, slot, true);
            }
        }
    }
    return r;
}

b3BodyId body_sync_body(const body_sync_t *s, body_sync_id_t id) {
    return sync_authority_body_const(&s->authority, id) ? s->entries[body_sync_id_slot(id)].body : b3_nullBodyId;
}

bool body_sync_authority(const body_sync_t *s, body_sync_id_t id, body_sync_authority_t *out) {
    const sync_authority_body_t *b = sync_authority_body_const(&s->authority, id);
    if (!b) {
        return false;
    }
    sync_authority_describe(&s->authority, b, out);
    return true;
}

bool body_sync_contact_number(const body_sync_t *s, body_sync_id_t id, uint16_t *number) {
    const sync_authority_body_t *b = sync_authority_body_const(&s->authority, id);
    return b && sync_authority_contact_number(&s->authority, b, number);
}

body_sync_contact_verdict_t body_sync_check_contact(const body_sync_t *s, uint8_t seat, body_sync_id_t agent, uint16_t number,
                                                    body_sync_id_t target, uint32_t contact_tick, body_sync_contact_t *out) {
    body_sync_contact_t scratch;
    out = out ? out : &scratch;
    *out = (body_sync_contact_t){.gap = INFINITY};
    float ticks = seat < s->config.seats ? evidence_ticks(s, seat) : 0.0f;
    const sync_authority_ended_t *ended;
    uint32_t grace = s->plant_end_grace_zero ? 0u : (uint32_t)ceilf(ticks);
    body_sync_contact_verdict_t verdict = sync_authority_check_contact(&s->authority, seat, agent, number, grace, &ended);
    if (verdict == BODY_SYNC_CONTACT_STALE || agent == target || !sync_authority_body_const(&s->authority, target)) {
        return BODY_SYNC_CONTACT_STALE;
    }
    const entry_t *g = &s->entries[body_sync_id_slot(agent)], *t = &s->entries[body_sync_id_slot(target)];
    if (!b3Body_IsValid(g->body) || !b3Body_IsValid(t->body)) {
        return BODY_SYNC_CONTACT_STALE;
    }
    out->ended = ended != NULL;
    out->ended_age_ticks = ended ? s->authority.now - ended->tick : 0u;
    sync_contact_scene_t scene = {.target_speed = speed_of(t->body), .tick_hz = s->config.tick_hz, .max_speed = s->config.max_speed,
                                  .contact_tick = contact_tick, .window_ticks = (uint32_t)ceilf(ticks)};
    b3AABB target_box = b3Body_ComputeAABB(t->body);
    /* A target the claimant's seat moves itself (one it took at the contact) is judged where its
       own taken states put it at the contact, not where it went since. */
    const sync_authority_body_t *tb = sync_authority_body_const(&s->authority, target);
    const sync_authority_pose_t *then = tb ? sync_authority_pose_at(&s->authority, tb, seat, contact_tick, (uint32_t)ceilf(ticks)) : NULL;
    /* Before its first state, the claimant took it at the contact: where the host had it then. */
    bool taken_then = !then && tb && tb->seat == seat && tb->granted_take && tb->take_pose_known &&
                      (contact_tick - tb->take_tick <= SYNC_POLICY_CHORD_TICKS_MAX || tb->take_tick - contact_tick <= SYNC_POLICY_CHORD_TICKS_MAX);
    /* Otherwise it is the host's body as it is now, put back along its own velocity. */
    b3Vec3 v = b3Body_GetLinearVelocity(t->body);
    scene.target_velocity[0] = v.x;
    scene.target_velocity[1] = v.y;
    scene.target_velocity[2] = v.z;
    scene.rewind = !then && !taken_then;
    if (then || taken_then) {
        const float *at = then ? then->position : tb->take_at;
        b3Vec3 now = b3Body_GetPosition(t->body), d = {at[0] - now.x, at[1] - now.y, at[2] - now.z};
        target_box.lowerBound = b3Add(target_box.lowerBound, d);
        target_box.upperBound = b3Add(target_box.upperBound, d);
    }
    contact_boxes(target_box, b3Body_ComputeAABB(g->body), b3Body_GetPosition(g->body), &scene);
    sync_authority_contact_measure(&s->authority, agent, seat, ended, &scene, &out->gap, &out->reach, &out->approach_max);
    out->slop = SYNC_POLICY_TAKE_SLOP_M;
    return verdict;
}

bool body_sync_is_local(const body_sync_t *s, body_sync_id_t id) {
    const sync_authority_body_t *b = sync_authority_body_const(&s->authority, id);
    return b && sync_authority_local(&s->authority, b);
}

static uint8_t locks_bits(b3MotionLocks l);

/* A grant or a forced move carries the body as it is now, not as the last collect read it. */
static void note_live(body_sync_t *s, body_sync_id_t id) {
    sync_authority_body_t *a = sync_authority_body(&s->authority, id);
    b3BodyId body = s->entries[body_sync_id_slot(id)].body;
    if (a && b3Body_IsValid(body)) {
        sync_authority_note_motion(&s->authority, a, b3Body_GetType(body) == b3_kinematicBody, locks_bits(b3Body_GetMotionLocks(body)));
    }
}

static void resume(body_sync_t *s, uint32_t slot, bool was_copy);
static bool within_rest_drift(const entry_t *e, const float p[3], const float q[4]);

body_sync_result_t body_sync_claim(body_sync_t *s, body_sync_id_t id, body_sync_hold_t hold) {
    body_sync_result_t r = sync_authority_claim(&s->authority, id, hold);
    /* The claim makes the body the caller's at once, and the caller may move it before the next
       apply (a grab carries it to the hand): it takes over now, from the pose the claimant shows,
       as a take does. A placement at the newest state would leave its jump in the render offset,
       and the caller's move would carry that offset off the hand. */
    uint32_t slot = body_sync_id_slot(id);
    if (r == BODY_SYNC_OK && s->entries[slot].copy_mode && body_sync_is_local(s, id)) {
        s->entries[slot].keep_own = !is_host(s); /* the host's claim is a forced move: from the owner's newest state */
        resume(s, slot, true);
    }
    return r;
}
body_sync_result_t body_sync_release(body_sync_t *s, body_sync_id_t id) {
    body_sync_result_t r = sync_authority_release(&s->authority, id);
    /* The host's release lets go of the body as body_sync_set_holder to none does. */
    if (r == BODY_SYNC_OK && is_host(s)) {
        let_go(s, body_sync_id_slot(id), false);
    }
    return r;
}
bool body_sync_poll_claim(body_sync_t *s, body_sync_claim_event_t *out) { return sync_authority_poll(&s->authority, out); }

/* Host: a copy moved from guest `from` to another guest. What the host received of it is the old
   owner's flight past the move: a host claim before the new owner's first state goes on from the
   copy as shown, not from that flight; the copy plays the old owner's snapshots no further than
   now and holds still, since extrapolated they fly it on from where the new owner has it; and her
   first pose is a placement the render offset glides, since at the move the host shows the
   flight a round trip of hers past where she took it. */
static void host_handover(body_sync_t *s, uint32_t slot, uint8_t from) {
    const sync_authority_body_t *a = &s->authority.bodies[slot];
    if (!is_host(s) || from == BODY_SYNC_SEAT_HOST || a->seat == BODY_SYNC_SEAT_HOST || a->seat == from || s->authority.plant_move_keeps_received ||
        s->authority.plant_handover_keeps_flight) {
        return;
    }
    s->receiver.bodies[slot].has = false;
    s->receiver.bodies[slot].fresh = false;
    sync_playback_end(&s->playback, (uint16_t)slot);
    s->entries[slot].handover = true;
}

static body_sync_result_t answer(body_sync_t *s, const body_sync_claim_event_t *claim, bool granted, uint8_t grant_as) {
    if (!claim) {
        return sync_authority_answer(&s->authority, claim, granted, grant_as);
    }
    note_live(s, claim->id);
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, claim->id);
    uint8_t from = a ? a->seat : BODY_SYNC_SEAT_HOST;
    body_sync_result_t r = sync_authority_answer(&s->authority, claim, granted, grant_as);
    if (r == BODY_SYNC_OK && a) {
        host_handover(s, body_sync_id_slot(claim->id), from);
    }
    return r;
}

body_sync_result_t body_sync_answer(body_sync_t *s, const body_sync_claim_event_t *claim, bool granted) {
    return answer(s, claim, granted, SYNC_AUTHORITY_AS_CLAIMED);
}

body_sync_result_t body_sync_answer_as(body_sync_t *s, const body_sync_claim_event_t *claim, body_sync_hold_t hold) {
    return answer(s, claim, true, (uint8_t)hold);
}

uint32_t body_sync_agent_overflow(const body_sync_t *s) { return s ? s->authority.agents_unringed : 0u; }
body_sync_result_t body_sync_assign(body_sync_t *s, body_sync_id_t id, uint8_t seat, body_sync_hold_t hold) {
    note_live(s, id);
    const sync_authority_body_t *was = sync_authority_body_const(&s->authority, id);
    uint8_t from = was ? was->seat : BODY_SYNC_SEAT_HOST;
    body_sync_result_t r = sync_authority_assign(&s->authority, id, seat, hold);
    if (r == BODY_SYNC_OK && was) {
        host_handover(s, body_sync_id_slot(id), from);
    }
    /* A move to this side takes over now, from the owner's newest state as the host's claim does,
       so what the caller does next (a recall puts the body home) is not undone at the next apply. */
    uint32_t slot = body_sync_id_slot(id);
    entry_t *e = &s->entries[slot];
    if (r != BODY_SYNC_OK || !body_sync_is_local(s, id) || !b3Body_IsValid(e->body)) {
        return r;
    }
    if (e->copy_mode) {
        e->keep_own = false;
        resume(s, slot, true);
    } else {
        /* Never a copy here (a grant this tick, before the apply that would make it one): it goes
           on as this side simulates it, not in the motion of an older owner's states; its type
           follows the hold as at every move. */
        sync_authority_body_t *a = &s->authority.bodies[slot];
        a->resume = false;
        a->take_motion = false;
        bool kinematic = sync_authority_resume_kinematic(a);
        b3Body_SetType(e->body, kinematic ? b3_kinematicBody : b3_dynamicBody);
        sync_authority_applied(a, kinematic, locks_bits(b3Body_GetMotionLocks(e->body)));
    }
    return r;
}
body_sync_result_t body_sync_teleported(body_sync_t *s, body_sync_id_t id) {
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    if (!a) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!sync_authority_local(&s->authority, a)) {
        return invalid(s, "teleported: a copy's pose is its owner's");
    }
    entry_t *e = &s->entries[body_sync_id_slot(id)];
    sync_offset_clear(&e->offset);
    e->lost_glide = false;
    return BODY_SYNC_OK;
}
body_sync_result_t body_sync_set_holder(body_sync_t *s, body_sync_id_t id, body_sync_id_t holder) {
    body_sync_result_t r = sync_authority_set_holder(&s->authority, id, holder);
    if (r == BODY_SYNC_OK && holder == BODY_SYNC_ID_NONE) {
        let_go(s, body_sync_id_slot(id), false);
    }
    return r;
}
body_sync_result_t body_sync_set_flags(body_sync_t *s, body_sync_id_t id, uint8_t flags) { return sync_authority_set_flags(&s->authority, id, flags); }
body_sync_result_t body_sync_set_base_motion(body_sync_t *s, body_sync_id_t id, bool kinematic) {
    body_sync_result_t r = sync_authority_set_base_motion(&s->authority, id, kinematic);
    if (r != BODY_SYNC_OK) {
        return r;
    }
    /* Free now, it takes the type at once; a held one takes it when its holder lets go
       (body_sync_set_holder to none, or the holder's unbind), and one still to take over from its
       copy takes it at that resume. */
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    entry_t *e = &s->entries[body_sync_id_slot(id)];
    if (a->holder == BODY_SYNC_ID_NONE && !e->copy_mode && b3Body_IsValid(e->body)) {
        b3Body_SetType(e->body, kinematic ? b3_kinematicBody : b3_dynamicBody);
    }
    return BODY_SYNC_OK;
}
/* A copy's rare groups as of its playback time, only while they are its owner's: groups played of
   an earlier owner (kept since a guest owned the host's body, or the old owner's before the new
   one's first state) are another ownership's, and authority's own values answer instead. */
static bool played_is_owners(const body_sync_t *s, uint32_t slot, const sync_authority_body_t *a) {
    return s->playback.bodies[slot].has && s->playback.bodies[slot].timeline == a->seat;
}

uint8_t body_sync_flags(const body_sync_t *s, body_sync_id_t id) {
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    if (a && !sync_authority_local(&s->authority, a)) {
        uint8_t known = 0;
        const sync_rare_t *rare = sync_playback_rare(&s->playback, (uint16_t)body_sync_id_slot(id), &known);
        if ((known & SYNC_RARE_FLAGS) && played_is_owners(s, body_sync_id_slot(id), a)) {
            return rare->flags; /* as of the copy's playback time */
        }
    }
    return sync_authority_flags(&s->authority, id);
}

body_sync_result_t body_sync_set_data(body_sync_t *s, body_sync_id_t id, const void *data, uint32_t size) {
    return sync_authority_set_data(&s->authority, id, data, size);
}

uint32_t body_sync_data(const body_sync_t *s, body_sync_id_t id, void *out, uint32_t capacity) {
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    if (!a || !out) {
        return 0;
    }
    uint8_t known = 0;
    const sync_rare_t *rare = sync_playback_rare(&s->playback, (uint16_t)body_sync_id_slot(id), &known);
    if (sync_authority_local(&s->authority, a) || !(known & SYNC_RARE_DATA) || !played_is_owners(s, body_sync_id_slot(id), a)) {
        return sync_authority_data(&s->authority, id, out, capacity);
    }
    uint32_t size = rare->data_size; /* as of playback time */
    size = size < capacity ? size : capacity;
    memcpy(out, rare->data, size);
    return size;
}

void body_sync_set_peer_tick(body_sync_t *s, uint8_t seat, double tick) {
    (void)s;
    (void)seat;
    (void)tick;
}

static body_sync_result_t format(body_sync_t *s, uint8_t seat, const char *what) {
    snprintf(s->error, sizeof(s->error), "seat %u: %s", (unsigned)seat, what);
    s->traffic[seat].refused++;
    return BODY_SYNC_FORMAT;
}

/* The timeline a record plays on and its sample tick there. */
static void timeline_of(const sync_record_t *r, uint8_t seat, uint32_t tick, uint8_t *timeline, uint32_t *sample) {
    *timeline = r->origin.relayed ? r->origin.seat : seat;
    *sample = r->origin.relayed ? tick - r->origin.age : tick;
}

/* The groups the receiver keeps for a body, as authority reads them; `hold` and `flags` stand in
   for a group never received. */
static void note_received(body_sync_t *s, sync_authority_body_t *a, const sync_received_t *in, const sync_record_t *r, uint8_t hold,
                          uint8_t flags, bool motion, body_sync_traffic_t *t) {
    bool named = (in->known & SYNC_RARE_HOLDER) && in->rare.holder_slot < BODY_SYNC_BODIES_MAX;
    body_sync_id_t holder = named ? sync_authority_holder_id(&s->authority, in->rare.holder_slot, in->rare.holder_generation_low, SYNC_GEN_BITS)
                                  : BODY_SYNC_ID_NONE;
    /* A holder not bound here, or one that loops in this view, reads as none: counted stale, once,
       with the state that named it (the receiver keeps the group for the states after). A record
       not newer than the stored group did not merge its own, so it names nothing to count. */
    bool read = sync_authority_received(&s->authority, a, (in->known & SYNC_RARE_AUTHORITY) ? in->rare.hold : hold, holder,
                                        (in->known & SYNC_RARE_FLAGS) ? in->rare.flags : flags);
    t->stale += (r->rare.groups & SYNC_RARE_HOLDER) && in->rare_merged && ((named && holder == BODY_SYNC_ID_NONE) || !read) ? 1u : 0u;
    if (in->known & SYNC_RARE_MOTION) {
        sync_authority_received_base(a, in->rare.base_kinematic);
    }
    if (motion) {
        sync_authority_received_motion(a, (in->known & SYNC_RARE_MOTION) != 0, in->rare.kinematic, in->rare.locks);
    }
    if (in->known & SYNC_RARE_DATA) {
        sync_authority_received_data(a, in->rare.data_size, in->rare.data);
    }
}

/* A snapshot plays at its sample tick the groups the receiver took from its record, and none it
   did not: an older record's groups, late, are not the body's at that tick. */
static void file_pose(body_sync_t *s, uint8_t timeline, uint32_t sample, const sync_record_t *r, bool groups_taken) {
    if (groups_taken) {
        sync_playback_file(&s->playback, timeline, sample, r);
        return;
    }
    sync_record_t filed = *r;
    filed.rare.groups = 0;
    sync_playback_file(&s->playback, timeline, sample, &filed);
}

body_sync_result_t body_sync_receive_state(body_sync_t *s, uint8_t seat, uint32_t tick, const uint8_t *data, uint32_t size) {
    if (!seat_ok(s, seat) || !s->joined[seat] || (!is_host(s) && seat != BODY_SYNC_SEAT_HOST)) {
        return invalid(s, "receive_state: not a seat this side hears");
    }
    uint32_t count = 0;
    char why[96];
    if (!sync_packet_read(&s->codec, (uint8_t)s->config.seats, data, size, s->scratch, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why))) {
        return format(s, seat, why);
    }
    /* Only the host relays, and only a guest's body to another guest. No body holds itself: that
       is no ordering of honest states, and the packet goes whole. */
    for (uint32_t i = 0; i < count; i++) {
        const sync_record_t *r = &s->scratch[i];
        const sync_origin_t *o = &r->origin;
        if (o->relayed && (is_host(s) || o->seat == BODY_SYNC_SEAT_HOST || o->seat == s->config.seat)) {
            return format(s, seat, "a relayed record from a guest, or naming the host or this seat");
        }
        if ((r->rare.groups & SYNC_RARE_HOLDER) && r->rare.holder_slot == r->slot &&
            ((r->rare.holder_generation_low ^ r->generation_low) & SYNC_GEN_MASK) == 0) {
            return format(s, seat, "a body named its own holder");
        }
    }
    body_sync_traffic_t *t = &s->traffic[seat];
    t->received_bytes[BODY_SYNC_TRAFFIC_HEADER] += 1;
    for (uint32_t i = 0; i < count; i++) {
        const sync_record_t *r = &s->scratch[i];
        t->received_bytes[r->sim ? BODY_SYNC_TRAFFIC_SIM : BODY_SYNC_TRAFFIC_COPY] += sync_codec_record_bits(&s->codec, r) / 8u;
        body_sync_id_t id = sync_authority_holder_id(&s->authority, r->slot, r->generation_low, SYNC_GEN_BITS);
        sync_authority_body_t *a = sync_authority_body(&s->authority, id);
        if (!a) {
            t->stale++;
            sync_authority_old_owner_drop(&s->authority, seat, r->slot, r->generation_low, SYNC_GEN_BITS);
            continue;
        }
        uint8_t timeline;
        uint32_t sample;
        timeline_of(r, seat, tick, &timeline, &sample);
        /* Ownership first: a record whose sample the clock refuses below still brings the
           ownership and groups it carries, which its sender counts as delivered. */
        if (is_host(s)) {
            sync_intake_t intake = sync_receiver_host_intake(&s->receiver, seat, tick, r, a->seat, a->number);
            if (intake != SYNC_INTAKE_TAKE) {
                t->stale += intake == SYNC_INTAKE_STALE ? 1u : 0u;
                t->rejected += intake == SYNC_INTAKE_REJECTED ? 1u : 0u;
                if (intake == SYNC_INTAKE_REJECTED) {
                    sync_authority_old_owner_drop(&s->authority, seat, r->slot, a->generation, 16u);
                }
                continue;
            }
        } else {
            /* The host stamps every record with the ownership it was taken under: an older one is
               late, whatever its arrival; a newer one names the owner now, the authority group
               with it or not (sync_authority_state_order). */
            uint8_t hold = (r->rare.groups & SYNC_RARE_AUTHORITY) ? r->rare.hold : a->has_in ? a->in_hold : a->hold;
            if (!sync_authority_state_order(&s->authority, a, timeline, r->origin.number, hold)) {
                t->stale++;
                continue;
            }
        }
        /* A body this guest holds and claims nothing of: the host sends it nothing once a claim
           is granted, so a state still arriving is from before the grant, and played later (a
           rest pose at its spawn) it would pull the body back there. */
        const bool claiming = !is_host(s) && sync_authority_local(&s->authority, a);
        if (claiming && !a->claim_pending) {
            t->stale++;
            continue;
        }
        /* Its rare groups count as known at the host once this packet's fate comes back: a
           refusal then leaves a copy holding what the host holds (a hold its agents set going),
           not the groups from before the take. A claimant's motion is its own until then
           (sync_authority_note_motion). */
        const uint8_t held = claiming ? (a->has_in ? a->in_hold : (uint8_t)BODY_SYNC_HOLD_UNTIL_RELEASE) : 0u;
        /* A tick far ahead of its timeline's clock would drag every copy of that owner with it:
           alone its pose is dropped, a run of them restarts the clock (sync_playback_admit). */
        if (!sync_playback_admit(&s->playback, timeline, sample, s->now)) {
            t->rejected++;
            if (sync_receiver_merge_rare(&s->receiver, timeline, sample, r, false)) {
                sync_playback_groups_now(&s->playback, timeline, r);
                body_sync_authority_t now;
                sync_authority_describe(&s->authority, a, &now);
                note_received(s, a, &s->receiver.bodies[r->slot], r, claiming ? held : (uint8_t)now.hold,
                              claiming ? (a->has_in ? a->in_flags : a->flags) : a->flags, !claiming, t);
            }
            continue;
        }
        if (claiming) {
            /* Not applied, yet buffered: the host's state of a body this guest still claims is
               what the copy plays once it is one again. */
            const bool merged = sync_receiver_merge_rare(&s->receiver, timeline, sample, r, true);
            sync_playback_arrival(&s->playback, timeline, sample, s->now);
            file_pose(s, timeline, sample, r, merged);
            if (merged) {
                note_received(s, a, &s->receiver.bodies[r->slot], r, held, a->has_in ? a->in_flags : a->flags, false, t);
            }
            continue;
        }
        /* Ordered on the timeline its sample is on: on a guest, the host's or a relayed guest
           owner's, whose ticks run behind the host's by the relay's age. */
        if (!sync_receiver_store(&s->receiver, timeline, sample, r)) {
            t->stale++;
            continue;
        }
        s->entries[r->slot].in_number = a->number;
        if (is_host(s)) {
            sync_receiver_host_ordered(&s->receiver, seat, r->slot, tick);
        }
        /* The clock hears only what the seam took: a record dropped above moves no timeline. */
        sync_playback_arrival(&s->playback, timeline, sample, s->now);
        file_pose(s, timeline, sample, r, s->receiver.bodies[r->slot].rare_merged);
        body_sync_authority_t now;
        sync_authority_describe(&s->authority, a, &now);
        note_received(s, a, &s->receiver.bodies[r->slot], r, (uint8_t)now.hold, a->flags, true, t);
        if (is_host(s)) {
            sync_authority_received_pose(&s->authority, a, seat, tick, s->playback.timelines[seat].delay,
                                         s->config.max_speed / (float)s->config.tick_hz, s->receiver.bodies[r->slot].newest.position);
        }
    }
    return BODY_SYNC_OK;
}

body_sync_result_t body_sync_receive_record(body_sync_t *s, uint8_t seat, uint32_t tick, const uint8_t *data, uint32_t size) {
    if (!seat_ok(s, seat) || !s->joined[seat] || (!is_host(s) && seat != BODY_SYNC_SEAT_HOST)) {
        return invalid(s, "receive_record: not a seat this side hears");
    }
    char why[96];
    body_sync_traffic_t *t = &s->traffic[seat];
    if (sync_authority_receive(&s->authority, seat, tick, data, size, &t->stale, why, sizeof(why)) == BODY_SYNC_FORMAT) {
        return format(s, seat, why);
    }
    t->received_bytes[BODY_SYNC_TRAFFIC_AUTHORITY] += size;
    return BODY_SYNC_OK;
}

static b3Quat quat_of(const float q[4]) { return (b3Quat){{q[0], q[1], q[2]}, q[3]}; }

static uint8_t locks_bits(b3MotionLocks l) {
    return (uint8_t)(l.linearX | l.linearY << 1 | l.linearZ << 2 | l.angularX << 3 | l.angularY << 4 | l.angularZ << 5);
}

static b3MotionLocks locks_of(uint8_t bits) {
    return (b3MotionLocks){.linearX = (bits & 1u) != 0, .linearY = (bits & 2u) != 0, .linearZ = (bits & 4u) != 0,
                           .angularX = (bits & 8u) != 0, .angularY = (bits & 16u) != 0, .angularZ = (bits & 32u) != 0};
}

static void stop(b3BodyId body) {
    b3Body_SetLinearVelocity(body, (b3Vec3){0.0f, 0.0f, 0.0f});
    b3Body_SetAngularVelocity(body, (b3Vec3){0.0f, 0.0f, 0.0f});
}

/* The rest hold keeps a copy dynamic and pins it: Box3D drops every contact of a body whose type
   changes, and what rests on it loses its support for a step. Every axis is locked (Box3D zeroes a
   locked axis's velocity after each solve) and the mass is taken away: the contact solver weighs a
   linear lock by the body's mass, so locks alone would let what rests on it sink, where with no
   mass it meets the copy as it meets a kinematic body. */
static void pin(entry_t *e) {
    if (e->pinned) {
        return;
    }
    e->pin_mass = b3Body_GetMassData(e->body);
    e->pin_locks = locks_bits(b3Body_GetMotionLocks(e->body));
    b3Body_SetMotionLocks(e->body, locks_of(63u));
    b3Body_SetMassData(e->body, (b3MassData){.mass = 0.0f, .center = e->pin_mass.center, .inertia = b3Mat3_zero});
    e->pinned = true;
}

/* Out of the pin onto `locks`: back to the state before it (its locks, then its mass data, which
   a lock change that frees rotation would recompute from the shapes), then on to `locks` as Box3D
   would have taken the body there unpinned: rotation freed meanwhile gets the shapes' inertia, never
   the zero a fixed rotation saved. */
static void unpin(entry_t *e, b3MotionLocks locks) {
    if (!e->pinned) {
        return;
    }
    b3Body_SetMotionLocks(e->body, locks_of(e->pin_locks));
    b3Body_SetMassData(e->body, e->pin_mass);
    b3Body_SetMotionLocks(e->body, locks);
    e->pinned = false;
}

/* How deep two shapes on these transforms overlap, as Box3D's contact manifold measures it: the
   depth its solver pushes out and contact data reports. 0 when apart; false for a pair without a
   convex manifold (a compound, a mesh). */
static bool overlap_depth(b3ShapeId a, b3WorldTransform ta, b3ShapeId b, b3WorldTransform tb, float *depth) {
    b3ShapeType kind_a = b3Shape_GetType(a), kind_b = b3Shape_GetType(b);
    int rank_a = kind_a == b3_hullShape ? 2 : kind_a == b3_capsuleShape ? 1 : kind_a == b3_sphereShape ? 0 : -1;
    int rank_b = kind_b == b3_hullShape ? 2 : kind_b == b3_capsuleShape ? 1 : kind_b == b3_sphereShape ? 0 : -1;
    if (rank_a < 0 || rank_b < 0) {
        return false;
    }
    /* Each collider takes the higher of hull, capsule, sphere as its first shape. */
    if (rank_a < rank_b) {
        b3ShapeId sa = a;
        b3WorldTransform st = ta;
        int sr = rank_a;
        a = b, ta = tb, rank_a = rank_b;
        b = sa, tb = st, rank_b = sr;
    }
    b3LocalManifoldPoint points[B3_MAX_MANIFOLD_POINTS];
    b3LocalManifold m = {0};
    m.points = points;
    b3Transform b_in_a = b3InvMulWorldTransforms(ta, tb);
    b3SimplexCache simplex = {0};
    b3SATCache sat = {0};
    b3Sphere sphere_a, sphere_b;
    b3Capsule capsule_a, capsule_b;
    switch (rank_a * 3 + rank_b) {
    case 0:
        sphere_a = b3Shape_GetSphere(a), sphere_b = b3Shape_GetSphere(b);
        b3CollideSpheres(&m, B3_MAX_MANIFOLD_POINTS, &sphere_a, &sphere_b, b_in_a);
        break;
    case 3:
        capsule_a = b3Shape_GetCapsule(a), sphere_b = b3Shape_GetSphere(b);
        b3CollideCapsuleAndSphere(&m, B3_MAX_MANIFOLD_POINTS, &capsule_a, &sphere_b, b_in_a);
        break;
    case 4:
        capsule_a = b3Shape_GetCapsule(a), capsule_b = b3Shape_GetCapsule(b);
        b3CollideCapsules(&m, B3_MAX_MANIFOLD_POINTS, &capsule_a, &capsule_b, b_in_a);
        break;
    case 6:
        sphere_b = b3Shape_GetSphere(b);
        b3CollideHullAndSphere(&m, B3_MAX_MANIFOLD_POINTS, b3Shape_GetHull(a), &sphere_b, b_in_a, &simplex);
        break;
    case 7:
        capsule_b = b3Shape_GetCapsule(b);
        b3CollideHullAndCapsule(&m, B3_MAX_MANIFOLD_POINTS, b3Shape_GetHull(a), &capsule_b, b_in_a, &simplex);
        break;
    default:
        b3CollideHulls(&m, B3_MAX_MANIFOLD_POINTS, b3Shape_GetHull(a), b3Shape_GetHull(b), b_in_a, &sat);
        break;
    }
    float deepest = 0.0f;
    for (int i = 0; i < m.pointCount; i++) {
        deepest = fmaxf(deepest, -points[i].separation);
    }
    *depth = deepest;
    return true;
}

/* The shapes of a copy the overlap rule reads; one of more is met as a body of more shapes. */
#define COPY_SHAPES_MAX 16

/* The box a copy on a pose at `p` can reach, whatever the target rotation: its own box's half
   diagonal and its centre's distance from the origin, about p. */
static b3AABB query_box(b3BodyId copy, const float p[3]) {
    b3Vec3 at = b3Body_GetPosition(copy);
    b3AABB box = b3Body_ComputeAABB(copy);
    float half[3] = {0.5f * (box.upperBound.x - box.lowerBound.x), 0.5f * (box.upperBound.y - box.lowerBound.y), 0.5f * (box.upperBound.z - box.lowerBound.z)};
    float off[3] = {0.5f * (box.upperBound.x + box.lowerBound.x) - at.x, 0.5f * (box.upperBound.y + box.lowerBound.y) - at.y, 0.5f * (box.upperBound.z + box.lowerBound.z) - at.z};
    float reach = sqrtf(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]) + sqrtf(off[0] * off[0] + off[1] * off[1] + off[2] * off[2]);
    return (b3AABB){{p[0] - reach, p[1] - reach, p[2] - reach}, {p[0] + reach, p[1] + reach, p[2] + reach}};
}

typedef struct overlap_query {
    const body_sync_t *s;
    b3BodyId copy;
    b3ShapeId mine[COPY_SHAPES_MAX];
    int own;
    b3WorldTransform target;
    bool statics;
    bool whole; /* the copy has more shapes than mine holds */
    bool hit;
} overlap_query_t;

/* A convex shape of the copy as a GJK proxy turned to the target's rotation, its points relative
   to the target's origin, shrunk by Box3D's linear slop: a hull's points toward its centre by the
   slop on each local axis, so a thin side of a long hull comes in by the slop as well as its ends;
   a sphere's or a capsule's radius by the slop. False for any other shape. */
static bool shrunk_proxy(b3ShapeId shape, b3Quat turn, b3Vec3 points[B3_MAX_SHAPE_CAST_POINTS], b3ShapeProxy *proxy) {
    proxy->points = points;
    proxy->radius = 0.0f;
    switch (b3Shape_GetType(shape)) {
    case b3_sphereShape: {
        b3Sphere sphere = b3Shape_GetSphere(shape);
        points[0] = b3RotateVector(turn, sphere.center);
        proxy->count = 1;
        proxy->radius = fmaxf(sphere.radius - B3_LINEAR_SLOP, 0.0f);
        return true;
    }
    case b3_capsuleShape: {
        b3Capsule capsule = b3Shape_GetCapsule(shape);
        points[0] = b3RotateVector(turn, capsule.center1);
        points[1] = b3RotateVector(turn, capsule.center2);
        proxy->count = 2;
        proxy->radius = fmaxf(capsule.radius - B3_LINEAR_SLOP, 0.0f);
        return true;
    }
    case b3_hullShape: {
        const b3HullData *hull = b3Shape_GetHull(shape);
        if (!hull || hull->vertexCount > B3_MAX_SHAPE_CAST_POINTS) {
            return false;
        }
        const b3Vec3 *at = b3GetHullPoints(hull);
        for (int i = 0; i < hull->vertexCount; i++) {
            b3Vec3 d = b3Sub(at[i], hull->center);
            b3Vec3 v = {
                hull->center.x + copysignf(fmaxf(fabsf(d.x) - B3_LINEAR_SLOP, 0.0f), d.x),
                hull->center.y + copysignf(fmaxf(fabsf(d.y) - B3_LINEAR_SLOP, 0.0f), d.y),
                hull->center.z + copysignf(fmaxf(fabsf(d.z) - B3_LINEAR_SLOP, 0.0f), d.z),
            };
            points[i] = b3RotateVector(turn, v);
        }
        proxy->count = hull->vertexCount;
        return true;
    }
    default:
        return false;
    }
}

/* Box3D's own overlap of the copy's shapes on the target pose, each shrunk by the slop, with
   `body` as it is now: for a pair the manifold cannot measure (a mesh, a height field or a baked
   compound met by the copy, a copy of more shapes than mine holds). A shape no proxy holds counts
   as inside. */
static bool proxies_overlap(const overlap_query_t *q, b3BodyId body) {
    b3ShapeId shapes[COPY_SHAPES_MAX];
    if (b3Body_GetShapeCount(q->copy) > COPY_SHAPES_MAX) {
        return true;
    }
    int n = b3Body_GetShapes(q->copy, shapes, COPY_SHAPES_MAX);
    b3WorldTransform t = b3Body_GetTransform(body);
    b3Vec3 points[B3_MAX_SHAPE_CAST_POINTS];
    for (int i = 0; i < n; i++) {
        if (b3Shape_IsSensor(shapes[i])) {
            continue;
        }
        b3ShapeProxy proxy;
        if (!shrunk_proxy(shapes[i], q->target.q, points, &proxy)) {
            return true;
        }
        b3Filter g = b3Shape_GetFilter(shapes[i]);
        b3QueryFilter filter = b3DefaultQueryFilter();
        filter.categoryBits = g.categoryBits;
        filter.maskBits = g.maskBits;
        if (b3Body_OverlapShape(body, q->target.p, &proxy, filter, t)) {
            return true;
        }
    }
    return false;
}

/* A shape near the pose: inside it counts when its body is one this side simulates (anything
   not static that is not one of this seam's copies: its characters, what it owns, the game's
   own unbound bodies) or, when asked, static. */
static bool overlap_found(b3ShapeId shape, void *context) {
    overlap_query_t *q = context;
    b3BodyId body = b3Shape_GetBody(shape);
    if (B3_ID_EQUALS(body, q->copy) || b3Shape_IsSensor(shape)) {
        return true;
    }
    if (b3Body_GetType(body) == b3_staticBody) {
        if (!q->statics) {
            return true;
        }
    } else {
        uint32_t slot = hash_get(q->s, body);
        if (slot < BODY_SYNC_BODIES_MAX && !sync_authority_local(&q->s->authority, &q->s->authority.bodies[slot])) {
            return true;
        }
    }
    b3Filter f = b3Shape_GetFilter(shape);
    b3WorldTransform t = b3Body_GetTransform(body);
    bool unmeasured = q->whole;
    for (int i = 0; i < q->own && !unmeasured; i++) {
        b3Filter g = b3Shape_GetFilter(q->mine[i]);
        if (b3Shape_IsSensor(q->mine[i]) || (f.categoryBits & g.maskBits) == 0 || (g.categoryBits & f.maskBits) == 0) {
            continue;
        }
        float depth;
        if (!overlap_depth(shape, t, q->mine[i], q->target, &depth)) {
            unmeasured = true;
        } else if (depth > B3_LINEAR_SLOP) {
            q->hit = true;
            return false;
        }
    }
    if (unmeasured && proxies_overlap(q, body)) {
        q->hit = true;
        return false;
    }
    return true;
}

/* Whether a copy set on the pose (p, q) lies inside a body this side simulates (with `statics`,
   or inside static geometry), shape against shape where the two collide, deeper than Box3D's
   linear slop. Two pictures of a resting contact differ by the copy grid (SYNC_SOFT_HOLD_M,
   3.4 mm) and by how each world settled its pile: under the slop that is a resting contact, not
   an overlap. The depth is the manifold's, not a shrunk shape's: pulling a hull's corners in by
   the slop moves its faces in by less (a cube's by slop / sqrt(3)). A pair the manifold cannot
   measure goes to Box3D's overlap of shrunk shapes (proxies_overlap). */
static bool lands_inside(const body_sync_t *s, b3BodyId copy, const float p[3], const float q[4], bool statics) {
    overlap_query_t query = {.s = s, .copy = copy, .target = {{p[0], p[1], p[2]}, quat_of(q)}, .statics = statics};
    query.own = b3Body_GetShapes(copy, query.mine, COPY_SHAPES_MAX);
    b3AABB around = query_box(copy, p);
    query.whole = b3Body_GetShapeCount(copy) > COPY_SHAPES_MAX;
    b3World_OverlapAABB(s->config.world, around, b3DefaultQueryFilter(), overlap_found, &query);
    return query.hit;
}

/* lands_inside for a driven light copy's pose, each tick: a pose tested clear at the last apply
   stays clear while it is the same and no body this side simulates moved into its box since
   (gather_movers), so most copies of a resting heap skip the world query. A tick it was not asked
   breaks the chain: what moved then is not in this tick's movers. */
static bool lands_inside_held(const body_sync_t *s, entry_t *e, const float p[3], const float q[4]) {
    const float at[7] = {p[0], p[1], p[2], q[0], q[1], q[2], q[3]};
    bool held = e->clear_tick != 0u && e->clear_tick + 1u == s->now && !s->movers_over && memcmp(at, e->clear_at, sizeof(at)) == 0;
    if (held) {
        b3AABB box = query_box(e->body, p);
        for (uint32_t i = 0; i < s->mover_count && held; i++) {
            held = !b3AABB_Overlaps(box, s->movers[i]);
        }
    }
    if (held) {
        e->clear_tick = s->now;
        return false;
    }
    bool inside = lands_inside(s, e->body, p, q, false);
    e->clear_tick = inside ? 0u : s->now;
    memcpy(e->clear_at, at, sizeof(at));
    return inside;
}

/* The longest a placement waits on a body this side simulates: the host's answer to this side's
   touch lands within the longest pause (SYNC_SOFT_PAUSE_MAX_TICKS), so a pose inside this side's
   body for longer is no picture of its own push a loop late but where the owner holds the body. */
#define SYNC_PLACE_WAIT_TICKS SYNC_SOFT_PAUSE_MAX_TICKS

/* Whether a placement of this copy on (p, q) waits: the pose lies inside a body this side
   simulates, where the copy would fling it. A copy never drawn has no pose to keep and is placed
   at once. A drawn one waits at most SYNC_PLACE_WAIT_TICKS from the first tick it waited, then is
   placed all the same: the count stays full until place() or a clear pose starts it over. */
static bool place_waits(body_sync_t *s, entry_t *e, const float p[3], const float q[4]) {
    if (!e->shown || s->plant_place_in_agent) {
        e->place_wait = 0;
        return false;
    }
    if (e->place_wait >= SYNC_PLACE_WAIT_TICKS) {
        return false;
    }
    if (!lands_inside(s, e->body, p, q, false)) {
        e->place_wait = 0;
        return false;
    }
    e->place_wait++;
    return true;
}

static bool settled_near(b3BodyId body, const float p[3], const float q[4], const float position[3], const float rotation[4]);

/* The angle between two unit rotations; NaN in, NaN out. */
static float turn_of(const float a[4], const float b[4]) {
    float turn[3];
    sync_turn_between(a, b, turn);
    return sqrtf(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2]);
}

/* One pose to float noise: Box3D renormalises a moving kinematic body's rotation every step, a
   ulp or two that no placement should chase. */
static bool same_pose(const float p[3], const float q[4], const float position[3], const float rotation[4]) {
    for (int i = 0; i < 3; i++) {
        if (!(fabsf(p[i] - position[i]) <= 1e-6f)) {
            return false;
        }
    }
    for (int i = 0; i < 4; i++) {
        if (!(fabsf(q[i] - rotation[i]) <= 1e-6f)) {
            return false;
        }
    }
    return true;
}

static void pose_now(b3BodyId body, float position[3], float rotation[4]) {
    b3Vec3 p = b3Body_GetPosition(body);
    b3Quat q = b3Body_GetRotation(body);
    position[0] = p.x;
    position[1] = p.y;
    position[2] = p.z;
    rotation[0] = q.v.x;
    rotation[1] = q.v.y;
    rotation[2] = q.v.z;
    rotation[3] = q.s;
}

/* The fastest the other body of a contact closed on `target` at a point that acted in the last
   step, before the solve (sync_soft_pushed): the relative normal speed Box3D kept, less the
   target's own part of it at the velocities the apply left it with (a soft copy falling onto a
   still character is no push of hers). */
static float approach_speed(const body_sync_t *s, const b3ContactData *contact, b3BodyId target) {
    uint32_t slot = hash_get(s, target);
    const entry_t *t = slot < BODY_SYNC_BODIES_MAX ? &s->entries[slot] : NULL;
    bool target_b = B3_ID_EQUALS(b3Shape_GetBody(contact->shapeIdB), target);
    float fastest = 0.0f;
    for (int m = 0; m < contact->manifoldCount; m++) {
        b3Vec3 n = contact->manifolds[m].normal;
        for (int p = 0; p < contact->manifolds[m].pointCount; p++) {
            const b3ManifoldPoint *point = &contact->manifolds[m].points[p];
            if (point->totalNormalImpulse <= 0.0f) {
                continue;
            }
            /* normalVelocity is n.(vB - vA) at the point, n from A to B. */
            float own = 0.0f;
            if (t) {
                b3Vec3 r = target_b ? point->anchorB : point->anchorA;
                float v[3] = {t->step_v[0] + t->step_w[1] * r.z - t->step_w[2] * r.y, t->step_v[1] + t->step_w[2] * r.x - t->step_w[0] * r.z,
                              t->step_v[2] + t->step_w[0] * r.y - t->step_w[1] * r.x};
                own = n.x * v[0] + n.y * v[1] + n.z * v[2];
            }
            float approach = target_b ? own - point->normalVelocity : -(point->normalVelocity + own);
            fastest = approach > fastest ? approach : fastest;
        }
    }
    return fastest;
}

/* Whether a contact pushed its bodies apart at any point in the last step. */
static bool acted(const b3ContactData *contact) {
    for (int m = 0; m < contact->manifoldCount; m++) {
        for (int p = 0; p < contact->manifolds[m].pointCount; p++) {
            if (contact->manifolds[m].points[p].totalNormalImpulse > 0.0f) {
                return true;
            }
        }
    }
    return false;
}

/* Within what a solver settles a pose set at rest: the centre's move and the corners' move by the
   turn (times the half-diagonal) each within REST_HOLD_DRIFT_M, so a corner may move up to twice it
   (under 1 mm, drawn at once by a correction at rest). One summed allowance ended rests on a pile's
   own settling and broke more of them. A shapeless body reads its turn on a 1 m arm. */
static bool settled_near(b3BodyId body, const float p[3], const float q[4], const float position[3], const float rotation[4]) {
    float d[3] = {position[0] - p[0], position[1] - p[1], position[2] - p[2]};
    b3AABB box = b3Body_ComputeAABB(body);
    b3Vec3 half = {0.5f * (box.upperBound.x - box.lowerBound.x), 0.5f * (box.upperBound.y - box.lowerBound.y), 0.5f * (box.upperBound.z - box.lowerBound.z)};
    float arm = b3Length(half) > 0.0f ? b3Length(half) : 1.0f;
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) <= REST_HOLD_DRIFT_M && turn_of(q, rotation) * arm <= REST_HOLD_DRIFT_M;
}

/* Moves the physics pose and lets the render offset keep the drawn pose where it was. */
static void place(body_sync_t *s, entry_t *e, const float position[3], const float rotation[4]) {
    float p0[3], q0[4];
    pose_now(e->body, p0, q0);
    if (e->shown) {
        float d[3] = {position[0] - p0[0], position[1] - p0[1], position[2] - p0[2]};
        float moved = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        s->jumps++;
        s->jump_sum_m += (double)moved;
        s->jump_max_m = moved > s->jump_max_m ? moved : s->jump_max_m;
    }
    b3Body_SetTransform(e->body, (b3Vec3){position[0], position[1], position[2]}, quat_of(rotation));
    if (e->shown) {
        sync_offset_absorb(&e->offset, p0, q0, position, rotation);
    }
    e->placed = true;
    e->shown = true;
    e->place_wait = 0;
}

/* The drawn pose becomes the physics pose, nothing drawn moving, unless that pose lies inside a
   body this side simulates or static geometry: a bake is a placement, and the copy then keeps its
   pose and glides its offset out by the law. */
static void bake_offset(const body_sync_t *s, entry_t *e) {
    if (sync_offset_is_none(&e->offset)) {
        return;
    }
    float p[3], q[4], drawn[3], turned[4];
    pose_now(e->body, p, q);
    sync_offset_drawn(&e->offset, p, q, drawn, turned);
    if (!s->plant_bake_unchecked && lands_inside(s, e->body, drawn, turned, true)) {
        return;
    }
    b3Body_SetTransform(e->body, (b3Vec3){drawn[0], drawn[1], drawn[2]}, quat_of(turned));
    sync_offset_clear(&e->offset);
}

/* A body that turned or stays local takes its motion type from the hold
   (sync_authority_resume_kinematic), its locks from the record that moved it, or the state
   received, or the bind; the pose and velocities of the newest state received, the drawn pose
   kept by the render offset. */
static void resume(body_sync_t *s, uint32_t slot, bool was_copy) {
    sync_authority_body_t *a = &s->authority.bodies[slot];
    entry_t *e = &s->entries[slot];
    const sync_received_t *in = &s->receiver.bodies[slot];
    e->copy_mode = false;
    e->handover = false;
    e->confirmed = false;
    e->rest_own = false;
    e->rest_known = false;
    /* A wait run out as a copy would force a placement once the body turns back into one. */
    e->place_wait = 0;
    a->resume = false;
    sync_masks_restore(&e->masks, e->body);
    if (was_copy) {
        e->took = true;
        e->took_pending = a->claim_pending;
        e->took_any = sync_playback_newest(&s->playback, (uint16_t)slot, &e->took_tick);
    }
    /* Released after the newest state the host took of it, a moving body's last motion never came:
       a flight its contact ended (the release goes out from that tick's collect, after the step)
       has its newest state from before the contact. Still ahead of the copy, that state replays
       the owner's flight into the contact; once the copy has played past it, it has gone on its
       own motion and met here what it meets, and the state would fly it into that again: it goes
       on as it moves. */
    sync_play_t play;
    sync_playback_sample(&s->playback, (uint16_t)slot, &play);
    bool unheard_end = a->released && in->has && !in->newest.at_rest && (int32_t)(a->released_tick - in->tick) > 0 && play.known &&
                       (play.past || play.frozen) && !s->plant_resume_newest;
    a->released = false;
    bool was_simulated = b3Body_GetType(e->body) == b3_dynamicBody && !e->pinned;
    e->returned_leaned = false;
    e->rest_set = false;
    uint8_t locks = sync_authority_resume_locks(a, in->has && (in->known & SYNC_RARE_MOTION) != 0, in->rare.locks, locks_bits(e->bound_locks));
    /* Unpinned onto the locks it resumes with, before the type: a kinematic body's mass is Box3D's
       to clear. Taken, it wakes as a change of type would: pinned, it slept with its island, and
       asleep a flight taken from it would read as settled at once. */
    if (e->pinned) {
        unpin(e, locks_of(locks));
        b3Body_SetAwake(e->body, true);
    }
    bool kinematic = s->plant_adopt_type && in->has && (in->known & SYNC_RARE_MOTION) ? in->rare.kinematic : sync_authority_resume_kinematic(a);
    b3Body_SetType(e->body, kinematic ? b3_kinematicBody : b3_dynamicBody);
    if (!in->has && !was_copy && !a->take_motion) {
        sync_authority_applied(a, kinematic, locks_bits(b3Body_GetMotionLocks(e->body)));
        return;
    }
    b3Body_SetMotionLocks(e->body, locks_of(locks));
    sync_authority_applied(a, kinematic, locks);
    /* A body already local keeps the velocities it simulated (a throw made since the grant);
       only a copy taking over continues from the state received. */
    bool was_soft = e->soft;
    e->soft = false;
    /* A soft copy taken over keeps its own simulation: it is what this player saw, within the
       dead zone or the pause of its owner. */
    /* A take by interaction goes on from what this side shows: the newest state received may be
       older than the copy's pose (a body this side owned and returned, whose new rest pose from
       the host has not come yet). The host's take-back goes on from its own simulation alike. */
    bool keep_own = e->keep_own || (was_copy && a->hold == BODY_SYNC_HOLD_UNTIL_REST);
    e->keep_own = false;
    /* The side taking a copy over from its own picture (a guest's claim or take, the host's
       take-back) goes on from what it drew, its offset included: left in the offset, that glide
       would go on in a body it now simulates, and a grab would carry it off the hand. The other
       sides close their pictures by the law. */
    /* A body a guest returned at rest goes on from her rest pose on the host (README "Authority
       follows interaction", the return): the host's picture glides to it by the law. */
    bool returned_resting = is_host(s) && in->has && in->newest.at_rest;
    if (keep_own && was_copy && !returned_resting && !s->plant_take_unbaked) {
        bake_offset(s, e);
    }
    /* A copy this side simulated (driven dynamic) within the dead zone of a moving owner's last state
       keeps its pose, where its neighbours here let it lie, with the owner's velocities. A body
       returned at rest has none: the host confirmed its copy on her very rest pose, which it goes
       on from exactly. */
    bool keep_pose = false;
    keep_own = keep_own || (unheard_end && was_copy && was_simulated);
    /* Taken back from its copy, a flight goes on without the correction the copy carried: that
       is the copy catching up its owner, and the host's own simulation would carry it into what
       the flight strikes next. What it gained since as it coasted (falling, a knock) stays. */
    if (unheard_end && was_copy && was_simulated && !s->plant_flight_catch_up && !s->plant_copy_catch_up) {
        b3Vec3 v = b3Body_GetLinearVelocity(e->body);
        b3Body_SetLinearVelocity(e->body, (b3Vec3){v.x - e->carried_fix[0], v.y - e->carried_fix[1], v.z - e->carried_fix[2]});
    }
    memset(e->carried_fix, 0, sizeof(e->carried_fix));
    if (in->has && was_copy && was_simulated && !keep_own && (!returned_resting || s->plant_rest_dead_zone)) {
        float p[3], q[4], turn[3];
        pose_now(e->body, p, q);
        sync_turn_between(q, in->newest.rotation, turn);
        float dx = in->newest.position[0] - p[0], dy = in->newest.position[1] - p[1], dz = in->newest.position[2] - p[2];
        keep_pose = sqrtf(dx * dx + dy * dy + dz * dz) <= SYNC_SOFT_DEAD_M && sqrtf(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2]) <= SYNC_SOFT_DEAD_RAD;
    }
    /* Returned at rest, the host goes on from her pose, as she sets her body back on it, unless
       that pose now lies inside a body this side simulates or static geometry: its word may have
       crossed a knock that moved the copy (a word in flight is not taken back), and set back there
       the body would be flung. Then the copy is the truth it goes on from and her copy follows the
       host's. */
    if (returned_resting && was_copy && !keep_own) {
        memcpy(e->rest_at, in->newest.position, 3 * sizeof(float)); /* what within_rest_drift measures from */
        memcpy(e->rest_at + 3, in->newest.rotation, 4 * sizeof(float));
        float p[3], q[4];
        pose_now(e->body, p, q);
        if (s->plant_return_placed || within_rest_drift(e, p, q) || !lands_inside(s, e->body, in->newest.position, in->newest.rotation, true)) {
            place(s, e, in->newest.position, in->newest.rotation);
        }
        stop(e->body); /* her rest's velocities, nil */
        return;
    }
    if (in->has && was_copy && !was_soft && !keep_own) {
        if (!keep_pose) {
            place(s, e, in->newest.position, in->newest.rotation);
        }
        b3Body_SetLinearVelocity(e->body, (b3Vec3){in->velocity[0], in->velocity[1], in->velocity[2]});
        b3Body_SetAngularVelocity(e->body, (b3Vec3){in->angular[0], in->angular[1], in->angular[2]});
    }
    /* A copy its owner drove (a carry) moved at its driver's velocity, and no throw let it go:
       freed of its holder, it falls from rest, whichever picture it goes on from. */
    if (was_copy && !kinematic && in->has && (in->known & SYNC_RARE_MOTION) != 0 && in->rare.kinematic) {
        b3Body_SetLinearVelocity(e->body, (b3Vec3){0.0f, 0.0f, 0.0f});
        b3Body_SetAngularVelocity(e->body, (b3Vec3){0.0f, 0.0f, 0.0f});
    }
}

/* Whether a soft copy touches a body this side simulates (its own character, its thrown body). */
/* Whether a body this side simulates and that moves faster than a lean touches it. */
static bool touches_local(const body_sync_t *s, b3BodyId body) {
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(body, contacts, 16);
    for (int i = 0; i < n; i++) {
        bool touching = false;
        for (int m = 0; m < contacts[i].manifoldCount && !touching; m++) {
            touching = contacts[i].manifolds[m].pointCount > 0;
        }
        if (!touching || !b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
            continue;
        }
        b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
        b3BodyId toucher = B3_ID_EQUALS(a, body) ? b : a;
        uint32_t other = hash_get(s, toucher);
        b3Vec3 v = b3Body_GetLinearVelocity(toucher);
        /* A body of this side's that only leans on it (a character standing still) pauses nothing:
           the pull would wait for ever. */
        if (other < BODY_SYNC_BODIES_MAX && sync_authority_local(&s->authority, &s->authority.bodies[other]) &&
            v.x * v.x + v.y * v.y + v.z * v.z > SYNC_SOFT_TOUCH_SPEED * SYNC_SOFT_TOUCH_SPEED) {
            return true;
        }
    }
    return false;
}

/* The second layer's pause: the host's answer to this side's touch reaches its playback one
   round trip plus the playback delay later (2 ticks of margin for the host's step and the
   acknowledgement's wait), bounded by the layer's floor and cap. */
static uint16_t soft_pause(const body_sync_t *s) {
    return sync_soft_pause(sync_sender_round_trip(&s->sender, BODY_SYNC_SEAT_HOST), s->playback.timelines[BODY_SYNC_SEAT_HOST].delay);
}

/* A correction sets a body on a pose for the step `step`: the speed the move would have had as a
   sweep (its centre's plus its turn's at its half-diagonal), the fastest it shoves what lies on
   or against it (note_shoves). */
static void note_correction(const body_sync_t *s, entry_t *e, const float p[3], const float q[4], const float position[3], const float rotation[4],
                            uint32_t step) {
    float d[3] = {position[0] - p[0], position[1] - p[1], position[2] - p[2]};
    b3AABB box = b3Body_ComputeAABB(e->body);
    b3Vec3 half = {0.5f * (box.upperBound.x - box.lowerBound.x), 0.5f * (box.upperBound.y - box.lowerBound.y), 0.5f * (box.upperBound.z - box.lowerBound.z)};
    float speed = (sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + turn_of(q, rotation) * b3Length(half)) / s->dt;
    if (!(speed > 0.0f)) {
        return;
    }
    e->corrected_speed = e->corrected_step == step && e->corrected_speed > speed ? e->corrected_speed : speed;
    e->corrected_step = step;
}

/* A soft copy this tick: the part decides (sync_soft.h), the shell performs. */
static void settle_at(body_sync_t *s, entry_t *e, const float p[3], const float q[4], const float position[3], const float rotation[4]);

static void drive_soft(body_sync_t *s, uint32_t slot, const float p[3], const float q[4], const sync_play_t *play) {
    entry_t *e = &s->entries[slot];
    sync_soft_in_t in;
    memset(&in, 0, sizeof(in));
    memcpy(in.position, p, sizeof(in.position));
    memcpy(in.rotation, q, sizeof(in.rotation));
    b3Vec3 v = b3Body_GetLinearVelocity(e->body), w = b3Body_GetAngularVelocity(e->body);
    in.velocity[0] = v.x;
    in.velocity[1] = v.y;
    in.velocity[2] = v.z;
    in.angular[0] = w.x;
    in.angular[1] = w.y;
    in.angular[2] = w.z;
    in.asleep = !b3Body_IsAwake(e->body);
    /* A push pauses the pull as a moving touch does: a slow one stops its pusher in the step. */
    in.touches_local = e->pushed || (!in.asleep && touches_local(s, e->body));
    in.max_speed = s->config.max_speed;
    in.max_spin = s->config.max_spin;
    in.pause_ticks = soft_pause(s);
    in.owner_rests = e->owner_rests;
    /* Only a placement asks, and only the snap's distance or a stall's last tick may place. */
    float err[3] = {play->position[0] - p[0], play->position[1] - p[1], play->position[2] - p[2]};
    bool may_place = sqrtf(err[0] * err[0] + err[1] * err[1] + err[2] * err[2]) > SYNC_SOFT_SNAP_M || e->soft_state.stall + 1u >= SYNC_SOFT_STALL_TICKS;
    /* A wait once begun counts every tick, asked again or not, so it ends in its bound. */
    in.owner_in_agent = (may_place || e->place_wait > 0) && place_waits(s, e, play->position, play->rotation);
    in.place_now = !in.owner_in_agent && e->place_wait >= SYNC_PLACE_WAIT_TICKS;
    sync_soft_out_t out;
    sync_soft_decide(&e->soft_state, &in, e->soft_hit, play, &out);
    e->soft_hit = false;
    e->soft_paused = out.paused;
    switch (out.action) {
    case SYNC_SOFT_NONE:
        break;
    case SYNC_SOFT_PLACE:
        if (e->owner_rests) {
            settle_at(s, e, p, q, play->position, play->rotation);
        } else {
            place(s, e, play->position, play->rotation);
        }
        /* fall through: the owner's velocities go with the placement */
    case SYNC_SOFT_VELOCITY:
        b3Body_SetLinearVelocity(e->body, (b3Vec3){out.velocity[0], out.velocity[1], out.velocity[2]});
        b3Body_SetAngularVelocity(e->body, (b3Vec3){out.angular[0], out.angular[1], out.angular[2]});
        break;
    }
}

typedef struct own_near {
    const body_sync_t *s;
    b3BodyId self;
    bool found;
} own_near_t;

static bool find_own(b3ShapeId shape, void *context) {
    own_near_t *n = context;
    b3BodyId body = b3Shape_GetBody(shape);
    if (B3_ID_EQUALS(body, n->self) || b3Body_GetType(body) != b3_dynamicBody) {
        return true;
    }
    uint32_t slot = hash_get(n->s, body);
    n->found = slot >= BODY_SYNC_BODIES_MAX || sync_authority_local(&n->s->authority, &n->s->authority.bodies[slot]);
    return !n->found;
}

/* Whether a dynamic body this side simulates (bound or not) lies within `reach` of the copy's
   bounds: what its step may strike. */
static bool meets_own_body(const body_sync_t *s, b3BodyId copy, float reach) {
    b3AABB box = b3Body_ComputeAABB(copy);
    box.lowerBound = (b3Vec3){box.lowerBound.x - reach, box.lowerBound.y - reach, box.lowerBound.z - reach};
    box.upperBound = (b3Vec3){box.upperBound.x + reach, box.upperBound.y + reach, box.upperBound.z + reach};
    own_near_t n = {.s = s, .self = copy};
    b3World_OverlapAABB(s->config.world, box, b3DefaultQueryFilter(), find_own, &n);
    return n.found;
}

/* Near a body this side simulates, a guest's flight driven never moves faster than its owner as
   played, and coasting carries no correction (drive_copy): the correction only steers it onto the
   owner's path, and speed past the owner's (playback catching up its clock, the path rejoined
   after lost states) would strike harder than the owner did. A speed, not a direction: the copy
   brings no more energy than the owner's body, whatever the contact's normal. Away from those
   bodies it catches up freely. */
/* A copy's motion goes into Box3D within max_speed and max_spin: it is its owner's untrusted
   word plus a correction, which may add past the caps what the wire kept under them. `v` and
   `w` read what was set. */
static void set_copy_motion(const body_sync_t *s, b3BodyId body, float v[3], float w[3]) {
    sync_limit3(v, s->config.max_speed);
    sync_limit3(w, s->config.max_spin);
    b3Body_SetLinearVelocity(body, (b3Vec3){v[0], v[1], v[2]});
    b3Body_SetAngularVelocity(body, (b3Vec3){w[0], w[1], w[2]});
}

static void cap_flight(const body_sync_t *s, b3BodyId copy, float owner, float v[3]) {
    float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (speed > owner && !s->plant_flight_catch_up && !s->plant_copy_catch_up && meets_own_body(s, copy, speed * s->dt)) {
        for (int i = 0; i < 3; i++) {
            v[i] *= owner / speed;
        }
    }
}

/* Host: its copy of a guest's body owned by interaction stands on her newest state, a rest of the
   ownership it holds for her: confirmed to her once per episode, the stamp she sent echoed, so she
   gives the body up only onto a copy that held that very rest (README "The return"). A state kept
   from an earlier owner or number (a hand-over within one tick) confirms nothing. */
static void confirm_rest(body_sync_t *s, uint32_t slot, const sync_play_t *play) {
    const sync_authority_body_t *a = &s->authority.bodies[slot];
    entry_t *e = &s->entries[slot];
    const sync_received_t *in = &s->receiver.bodies[slot];
    if (!is_host(s) || a->seat == BODY_SYNC_SEAT_HOST || (a->has_in ? a->in_hold : a->hold) != BODY_SYNC_HOLD_UNTIL_REST || !play->at_rest || !in->has ||
        !in->newest.at_rest || !in->newest.rest_stamped || in->from != a->seat || e->in_number != a->number || !played_is_owners(s, slot, a)) {
        return;
    }
    float p[3], q[4];
    pose_now(e->body, p, q);
    if (!settled_near(e->body, p, q, in->newest.position, in->newest.rotation)) {
        return;
    }
    if (e->confirmed && e->confirmed_number == a->number && e->confirmed_stamp == in->newest.rest_stamp &&
        same_pose(e->confirmed_at, e->confirmed_at + 3, in->newest.position, in->newest.rotation)) {
        return;
    }
    sync_authority_rest_held(&s->authority, body_sync_id_make(slot, a->generation), in->newest.rest_stamp);
    e->confirmed = true;
    e->confirmed_number = a->number;
    e->confirmed_stamp = in->newest.rest_stamp;
    memcpy(e->confirmed_at, in->newest.position, 3 * sizeof(float));
    memcpy(e->confirmed_at + 3, in->newest.rotation, 4 * sizeof(float));
}

/* A correction of a copy at rest: physics set on the pose, never driven there, so no velocity
   carries what lies on it. A remainder within the layer's dead zone (the precision worlds at rest
   are held to), which the render offset would close whole at the next apply anyway (its least
   step, README "Playback"), is drawn where physics is at once, the same move a tick sooner; a
   larger one is placed, the offset gliding it. */
static void settle_at(body_sync_t *s, entry_t *e, const float p[3], const float q[4], const float position[3], const float rotation[4]) {
    /* Only a copy held at rest moves on its owner's word alone; one this side pushed or leaned on
       moves back from that touch, which is this side's own motion (note_shoves). */
    if (e->rest_held && !e->pushed && !e->leaned) {
        note_correction(s, e, p, q, position, rotation, s->now);
    }
    float d[3] = {position[0] - p[0], position[1] - p[1], position[2] - p[2]};
    /* Drawn at once only with no glide under way: on one, the remainder joins the glide and its
       per-tick cap, so the drawn pose never moves more in a tick than the law allows. */
    if (sync_offset_is_none(&e->offset) && sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) <= SYNC_SOFT_DEAD_M &&
        turn_of(q, rotation) <= SYNC_SOFT_DEAD_RAD) {
        b3Body_SetTransform(e->body, (b3Vec3){position[0], position[1], position[2]}, quat_of(rotation));
        e->placed = true;
        e->shown = true;
        e->place_wait = 0;
        return;
    }
    place(s, e, position, rotation);
}

/* A copy in the rest hold placed by its owner's step. */
static void hold_step(body_sync_t *s, entry_t *e, const float p[3], const float q[4], const float position[3], const float rotation[4]) {
    settle_at(s, e, p, q, position, rotation);
}

/* Whether a contact point of `body` lies along `err` and within its length: what it touches there
   holds it off the pose `err` leads to. A press need not have acted this step: left standing, the
   copy pushes nothing, and the contact carries no impulse until the next drive. */
static bool pressed_toward(b3BodyId body, const float err[3], float reach) {
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(body, contacts, 16);
    for (int i = 0; i < n; i++) {
        if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
            continue;
        }
        float sign = B3_ID_EQUALS(b3Shape_GetBody(contacts[i].shapeIdB), body) ? -1.0f : 1.0f;
        for (int m = 0; m < contacts[i].manifoldCount; m++) {
            /* It holds the copy off only if the move runs into it (`along` reaches a point's
               separation) and leaves less than a step of the copy grid to close beside it, the
               least a still owner's pose is followed by: a floor under a sideways error is no press. */
            b3Vec3 to = b3MulSV(sign, contacts[i].manifolds[m].normal);
            float along = to.x * err[0] + to.y * err[1] + to.z * err[2];
            float beside = reach * reach - along * along;
            if (!(along > 0.0f) || beside > SYNC_SOFT_HOLD_M * SYNC_SOFT_HOLD_M) {
                continue;
            }
            for (int k = 0; k < contacts[i].manifolds[m].pointCount; k++) {
                if (contacts[i].manifolds[m].points[k].separation <= along) {
                    return true;
                }
            }
        }
    }
    return false;
}

/* An agent's copy (a character, or a body one carries) of an owner standing still, within the rest
   tolerance of her pose (SYNC_SOFT_DEAD_M) and the hold's turn band of her facing, held off it by what it touches and not closing on it,
   is left where it stands: her pose was set against her own pictures of what she stands among,
   which in this world lie a few millimetres off, and a drive onto it presses them every tick, so
   they creep and never sleep. A copy closing at under half the drive's rate (a free one closes
   1/SYNC_CORRECT_TICKS of its error a tick) is not closing. A press that yields is closed on. */
static bool agent_pressed(const body_sync_t *s, entry_t *e, const sync_authority_body_t *a, const float p[3], const float q[4],
                          const sync_play_t *play) {
    float err[3] = {play->position[0] - p[0], play->position[1] - p[1], play->position[2] - p[2]};
    float now = sqrtf(err[0] * err[0] + err[1] * err[1] + err[2] * err[2]), before = e->press_err;
    e->press_err = now;
    body_sync_id_t holder = a->has_in ? a->in_holder : a->holder; /* a copy's carrier is its owner's */
    bool agent = e->body_class == BODY_SYNC_CLASS_CHARACTER || holder != BODY_SYNC_ID_NONE;
    float v = sqrtf(play->velocity[0] * play->velocity[0] + play->velocity[1] * play->velocity[1] + play->velocity[2] * play->velocity[2]);
    float w = sqrtf(play->angular[0] * play->angular[0] + play->angular[1] * play->angular[1] + play->angular[2] * play->angular[2]);
    if (s->plant_agent_pressed || !agent || !(v < SYNC_CORRECT_STILL_SPEED) || !(w < SYNC_CORRECT_STILL_SPIN) || !(now <= SYNC_SOFT_DEAD_M) ||
        !(turn_of(q, play->rotation) <= SYNC_CORRECT_REST_RAD)) {
        return false;
    }
    bool closing = before > 0.0f && before - now >= 0.5f * before / SYNC_CORRECT_TICKS;
    return !closing && pressed_toward(e->body, err, now);
}

/* Whether a dynamic body this side owns rests on or against `body`: a contact between them acted
   in the last step. */
static bool own_leans_on(const body_sync_t *s, b3BodyId body) {
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(body, contacts, 16);
    for (int i = 0; i < n; i++) {
        if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
            continue;
        }
        b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
        b3BodyId other = B3_ID_EQUALS(a, body) ? b : a;
        if (b3Body_GetType(other) != b3_dynamicBody) {
            continue;
        }
        uint32_t slot = hash_get(s, other);
        if (slot < BODY_SYNC_BODIES_MAX && !sync_authority_local(&s->authority, &s->authority.bodies[slot])) {
            continue;
        }
        if (acted(&contacts[i])) {
            return true;
        }
    }
    return false;
}

/* Whether the island `body` lies in (its touching contacts between dynamic bodies, followed) holds
   a body this side simulates: one bound and local, or one the seam does not know. */
static bool island_has_own(const body_sync_t *s, b3BodyId body) {
    bool seen[BODY_SYNC_BODIES_MAX] = {0};
    uint16_t queue[BODY_SYNC_BODIES_MAX];
    uint32_t start = hash_get(s, body), count = 0;
    if (start >= BODY_SYNC_BODIES_MAX) {
        return true;
    }
    seen[start] = true;
    queue[count++] = (uint16_t)start;
    for (uint32_t k = 0; k < count; k++) {
        b3BodyId at = s->entries[queue[k]].body;
        b3ContactData contacts[16];
        int n = b3Body_GetContactData(at, contacts, 16);
        for (int i = 0; i < n; i++) {
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
                continue;
            }
            b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
            b3BodyId other = B3_ID_EQUALS(a, at) ? b : a;
            if (b3Body_GetType(other) != b3_dynamicBody) {
                continue;
            }
            uint32_t slot = hash_get(s, other);
            if (slot >= BODY_SYNC_BODIES_MAX || sync_authority_local(&s->authority, &s->authority.bodies[slot])) {
                return true;
            }
            if (!seen[slot]) {
                seen[slot] = true;
                queue[count++] = (uint16_t)slot;
            }
        }
    }
    return false;
}

/* A copy this tick: its hold, then a move to its playback pose within the seam's speeds. */
/* A copy's current type as its owner last sent it; before the owner's motion is known, the rule
   on what it was bound with (a late joiner's table carries the host's): held or a kinematic base. */
static bool copy_kinematic(const body_sync_t *s, uint32_t slot) {
    const sync_received_t *in = &s->receiver.bodies[slot];
    const sync_authority_body_t *a = &s->authority.bodies[slot];
    if (in->has && (in->known & SYNC_RARE_MOTION)) {
        return in->rare.kinematic;
    }
    body_sync_authority_t now;
    sync_authority_describe(&s->authority, a, &now);
    return now.holder != BODY_SYNC_ID_NONE || now.base_kinematic;
}

static void drive_copy(body_sync_t *s, uint32_t slot) {
    sync_authority_body_t *a = &s->authority.bodies[slot];
    entry_t *e = &s->entries[slot];
    const sync_received_t *in = &s->receiver.bodies[slot];
    /* A body back from this side: what its owner sent before the take is stale once the take was
       confirmed (entry_t.took), and is dropped before anything here reads the playback. */
    if (!e->copy_mode && e->took && e->took_any && !e->took_pending) {
        sync_playback_forget_until(&s->playback, (uint16_t)slot, e->took_tick);
    }
    sync_play_t play;
    sync_playback_sample(&s->playback, (uint16_t)slot, &play);
    if (s->plant_copy_catch_up && is_host(s) && play.known && in->has && a->seat != BODY_SYNC_SEAT_HOST &&
        (a->has_in ? a->in_hold : a->hold) == BODY_SYNC_HOLD_UNTIL_SETTLED) {
        memcpy(play.position, in->newest.position, sizeof(play.position));
        memcpy(play.velocity, in->velocity, sizeof(play.velocity));
    }
    /* A body its owner moves fast is in flight there (an owner's own throw has no hold to say
       so): it is driven along the owner's path, and soft again once it has slowed. */
    float owner_speed = sqrtf(play.velocity[0] * play.velocity[0] + play.velocity[1] * play.velocity[1] + play.velocity[2] * play.velocity[2]);
    e->owner_flying = play.known && (e->owner_flying ? owner_speed >= SYNC_SOFT_LAND_SPEED : owner_speed >= SYNC_SOFT_FLIGHT_SPEED);
    e->owner_speed = play.known ? owner_speed : 0.0f;
    bool owner_rests = sync_soft_owner_rests(&e->owner_still, &play);
    /* A body this side returned at rest has no state of the host's yet (what was played before
       the take is stale and dropped): the host holds the very pose it shows, so it rests there. */
    if (play.known) {
        e->returned_at_rest = false;
    } else if (e->returned_at_rest) {
        float p[3], q[4];
        pose_now(e->body, p, q);
        sync_soft_still_at(&e->owner_still, p, q);
        owner_rests = true;
    }
    e->owner_rests = owner_rests;
    float home_p[3], home_q[4], home_e[3], home_r[3];
    pose_now(e->body, home_p, home_q);
    for (int i = 0; i < 3; i++) {
        home_e[i] = play.position[i] - home_p[i];
    }
    sync_turn_between(home_q, play.rotation, home_r);
    /* Within a step of the copy grid the playback pose is this pose rounded, not a move. */
    bool grid_step = sqrtf(home_e[0] * home_e[0] + home_e[1] * home_e[1] + home_e[2] * home_e[2]) <= SYNC_SOFT_HOLD_M &&
                     sqrtf(home_r[0] * home_r[0] + home_r[1] * home_r[1] + home_r[2] * home_r[2]) <= SYNC_SOFT_HOLD_RAD;
    bool rest_hold = e->light && sync_soft_rest_hold(owner_rests, &e->soft_state, e->soft, e->marked == s->now + 1u);
    /* In flight a copy stays soft while a body this side simulates presses it or is about to
       meet it: the owner may move it that fast only because that body's copy there pushes it,
       and placed kinematic on the owner's older path it would land inside that body and fling
       it. Marks from copies (its own flight among them) do not count, or no flight is driven. */
    /* Another seat's throw, held until it settles, is driven on its owner's path at any speed,
       with the character bits: it strikes this side's characters as the flight rule says, soft
       only near this side's agents, where a kinematic body would fling them. */
    uint8_t hold_in = a->has_in ? a->in_hold : a->hold;
    bool settling = hold_in == BODY_SYNC_HOLD_UNTIL_SETTLED;
    bool flight_driven = (e->owner_flying || settling) && e->marked_own != s->now + 1u && !e->leaned;
    /* A driven copy never goes where this side's agent is: placed or swept onto a pose inside one
       it would fling it. It stays soft that step; the contact parts them, and it is driven again
       once its pose is clear. */
    /* A body this side returned stays dynamic while a body it still owns leans on it: the return
       sets it on the host's pose under that body's press, and the contact carries the press's
       impulse, which a pin would warm-start against the body's own mass once it turned soft. */
    e->returned_leaned = e->returned_leaned && own_leans_on(s, e->body);
    bool driven = flight_driven || (rest_hold && !e->returned_leaned);
    bool lands = e->light && driven && play.known && lands_inside_held(s, e, play.position, play.rotation);
    sync_hold_kind_t kind = sync_authority_hold_kind(&s->authority, a, copy_kinematic(s, slot),
                                                     e->light && (!driven || lands));
    bool dynamic = kind != SYNC_HOLD_DRIVEN, soft = kind == SYNC_HOLD_SOFT;
    /* The rest hold is the layer's, for a free copy only: no holder, not held until settled, its
       owner not kinematic (README "The second layer"); any other copy keeps its drive. */
    body_sync_id_t holder_in = a->has_in ? a->in_holder : a->holder;
    bool layer_free = holder_in == BODY_SYNC_ID_NONE && (!settling || s->plant_rest_held_on_flights) && !copy_kinematic(s, slot);
    e->rest_held = layer_free && rest_hold && kind == SYNC_HOLD_DRIVEN;
    /* A layer copy keeps the character bits, soft, in the rest hold or in flight (a throw held
       until settled among them): this side's own character pushes it, meets it at rest or is
       struck by it; any other driven LIGHT copy (the layer off, or held) lets the character
       through. */
    /* On the host a guest's body owned by interaction keeps them too: the host's character meets
       it, and that touch is how the host's agents come first. So does a guest's throw the host
       holds dynamic: its flight strikes the host's character as it strikes the thrower's copy. */
    bool owned_there = is_host(s) && e->light && a->seat != BODY_SYNC_SEAT_HOST &&
                       ((s->authority.mode == SYNC_POLICY_INTERACTION && hold_in == BODY_SYNC_HOLD_UNTIL_REST) ||
                        (hold_in == BODY_SYNC_HOLD_UNTIL_SETTLED && kind == SYNC_HOLD_CORRECTED));
    bool bits = soft || owned_there ||
                (e->light && sync_authority_hold_kind(&s->authority, a, copy_kinematic(s, slot), true) ==
                                 SYNC_HOLD_SOFT);
    e->layer = bits;
    if (bits) {
        sync_masks_restore(&e->masks, e->body);
    } else if (e->body_class == BODY_SYNC_CLASS_LIGHT && e->copy_mode) {
        sync_masks_clear(&e->masks, e->body, s->config.character_category);
    }
    /* A take that turns back into a copy while its claim still waited lost to the owner: what
       this side simulated since is the loser's picture, and the owner's is the playback pose. It
       is corrected at once, as a copy that strays (sync_soft_enter); a pause would let the loser's
       picture run on a round trip more. A touch of this side's pauses it as any copy's. Its
       placement glides as any other, up to SYNC_OFFSET_SNAP_M. */
    bool lost = !e->copy_mode && e->took && e->took_pending;
    if (lost) {
        float d[3];
        for (int i = 0; i < 3; i++) {
            d[i] = play.known ? home_p[i] + e->offset.position[i] - play.position[i] : 0.0f;
        }
        e->lost_count++;
        e->lost_hand_back = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        e->lost_glide = true;
    }
    if (soft && (!e->soft || !e->copy_mode)) {
        sync_soft_enter(&e->soft_state, !e->copy_mode && !lost, soft_pause(s));
        e->soft_hit = false;
    }
    bool from_local = !e->copy_mode;
    /* A driven copy's velocity is its drive's sweep to the next pose (a whole step of the copy grid
       in one tick, in the rest hold): turned soft, it starts from its owner's motion instead. */
    bool soft_from_driven = soft && e->copy_mode && (b3Body_GetType(e->body) == b3_kinematicBody || e->pinned);
    /* The rest hold pins a copy (pin()); its owner's type is the replicated one, and a kinematic
       copy stays kinematic. */
    bool pinned = e->rest_held && !s->plant_hold_kinematic && !s->plant_hold_sweep;
    b3MotionLocks locks = pinned ? locks_of(63u) : dynamic && (in->known & SYNC_RARE_MOTION) ? locks_of(in->rare.locks) : (b3MotionLocks){0};
    if (!pinned) {
        unpin(e, locks);
    }
    if (!e->copy_mode || (b3Body_GetType(e->body) == b3_dynamicBody) != (dynamic || pinned)) {
        /* A copy starts with a placement at its playback pose; a body that was local has a
           drawn pose, so that placement goes to the render offset instead of jumping. */
        if (!e->copy_mode) {
            e->placed = false;
            e->took = false;
            e->rest_own = false;
            e->confirmed = false;
            if (e->body_class == BODY_SYNC_CLASS_LIGHT && !bits) {
                sync_masks_clear(&e->masks, e->body, s->config.character_category);
            }
        }
        e->copy_mode = true;
        b3Body_SetType(e->body, dynamic || pinned ? b3_dynamicBody : b3_kinematicBody);
    }
    if (pinned) {
        pin(e);
    }
    /* A soft copy asleep (pinned, it slept with the island it rests in) meets a body of this
       side's late: a contact already touching wakes nothing. It is woken once one comes within a
       step of it; woken sooner, it settles out of the overlaps its rounded pose left, a move of
       its own before anything touched it. Box3D wakes a whole island, so only one that holds no
       body of this side's at rest. */
    if (soft && (e->met == s->now + 1u || e->pushed) && !b3Body_IsAwake(e->body) && !island_has_own(s, e->body)) {
        b3Body_SetAwake(e->body, true);
    }
    /* Asleep among bodies of this side's at rest, it stays so: a velocity set would wake the island
       the guard above left asleep. */
    if (soft_from_driven && (b3Body_IsAwake(e->body) || !island_has_own(s, e->body))) {
        b3Vec3 v = play.known ? (b3Vec3){play.velocity[0], play.velocity[1], play.velocity[2]} : b3Vec3_zero;
        b3Vec3 w = play.known ? (b3Vec3){play.angular[0], play.angular[1], play.angular[2]} : b3Vec3_zero;
        b3Body_SetLinearVelocity(e->body, v);
        b3Body_SetAngularVelocity(e->body, w);
    }
    if (soft && from_local) {
        e->placed = true; /* it goes on from its own simulation: no placement */
    } else if (!soft && e->soft && rest_hold && grid_step && !play.at_rest) {
        e->placed = true; /* its awake owner's rounded pose is the one it lies on: it stays */
    } else if (!soft && e->soft) {
        /* Soft to driven is a placement, the offset taking it: a kinematic sweep from where this
           side's prediction left it would bat the soft copies in its path at the sweep's speed. */
        e->placed = false;
    }
    e->soft = soft;
    e->soft_paused = false; /* drive_soft says otherwise */
    /* A kinematic copy turns to its owner's rotation, which a lock would stop; a dynamic one
       keeps its owner's locks as they change (a character stays upright). */
    if (locks_bits(b3Body_GetMotionLocks(e->body)) != locks_bits(locks)) {
        b3Body_SetMotionLocks(e->body, locks);
    }
    if (!play.known) {
        if (b3Body_IsAwake(e->body) && !dynamic) {
            stop(e->body); /* nothing to play yet: stay put */
        }
        return;
    }
    float p[3], q[4];
    pose_now(e->body, p, q);
    if (soft) {
        drive_soft(s, slot, p, q, &play);
        return;
    }
    uint32_t newest = 0;
    bool at_newest = play.waiting && sync_playback_newest(&s->playback, (uint16_t)slot, &newest);
    bool stalled = at_newest && e->waited && e->waited_at == newest;
    e->waited = at_newest;
    e->waited_at = newest;
    /* A flight is sent at the full rate, so playback with no later snapshot of it to play toward
       for a second tick (a delay of one meets each state as it comes), past it, or frozen, means
       its owner's next states are late or not coming (lost, a cut, the contact that ended it with
       its release not yet here): it goes on its own motion, meeting what is in its way once, as
       the owner's body did. Driven, the newest snapshot's velocity set again every tick would push
       on through whatever it met, and frozen, the pull back to the pose before the contact would.
       A slower body's states come less often, and between them it is fed forward; a handover holds
       its copy by its own rule. */
    if (dynamic && settling && !play.at_rest && (stalled || play.past || (play.frozen && !s->plant_frozen_drive)) && e->placed && !e->handover &&
        !s->plant_waiting_drive) {
        /* Coasting near a body this side simulates, it sheds the correction it carries, once:
           what is left is its owner's motion as last played, carried on as the owner's would be. */
        b3Vec3 now_v = b3Body_GetLinearVelocity(e->body);
        if (!s->plant_flight_catch_up && !s->plant_copy_catch_up && meets_own_body(s, e->body, b3Length(now_v) * s->dt)) {
            b3Vec3 now_w = b3Body_GetAngularVelocity(e->body);
            float v[3] = {now_v.x - e->carried_fix[0], now_v.y - e->carried_fix[1], now_v.z - e->carried_fix[2]}, w[3] = {now_w.x, now_w.y, now_w.z};
            set_copy_motion(s, e->body, v, w);
            memset(e->carried_fix, 0, sizeof(e->carried_fix));
        }
        return;
    }
    /* A copy that would need more than the seam's speeds to reach its pose in one step is placed
       there, the render offset taking the jump; a dynamic one also when its error passes the
       offset's reach, since its correction is bounded far below max_speed. */
    float err[3] = {play.position[0] - p[0], play.position[1] - p[1], play.position[2] - p[2]};
    bool far = sqrtf(err[0] * err[0] + err[1] * err[1] + err[2] * err[2]) > SYNC_CORRECT_PLACE_M;
    bool reachable = !(dynamic && far) && sync_drive_reachable(p, q, &play, s->dt, s->config.max_speed, s->config.max_spin);
    /* A body returned at rest stands on the host's own pose (the return by confirmation): the
       host's first states of it, rounded to the copy grid while the host's body is awake, are
       that pose within a step of the grid, and a first placement would only move it by the
       rounding out of the rest it was handed back in. */
    e->placed = e->placed || (rest_hold && !dynamic && grid_step);
    /* The handover ends at the new owner's first pose: her snapshots replaced the old owner's. */
    bool handed = e->handover && s->playback.bodies[slot].timeline == a->seat && !s->playback.bodies[slot].ended;
    if (handed) {
        e->placed = false;
    }
    /* The owner's state is the truth, and at rest it is exact: a copy off its owner's rest pose,
       dynamic or driven, is set on it, physics without velocity, its remainder drawn as settle_at
       says. No dead zone keeps a copy off it, so both worlds hold one pose. */
    /* Set on it once a rest: the solver then settles it within the drift bound. Set back there every
       tick, it pushed what it lies among out of the overlap again, and the island never slept. */
    e->rest_set = e->rest_set && play.at_rest;
    bool settled = e->rest_set && !s->plant_rest_replaced && settled_near(e->body, p, q, play.position, play.rotation);
    bool rest_off = play.at_rest && !settled && !same_pose(p, q, play.position, play.rotation) && !(s->plant_rest_dead_zone && dynamic && grid_step);
    /* A word stands for the copy as it stood: once its owner moves, or its copy is found knocked off
       the pose (further than its own step's settling, REST_HOLD_DRIFT_M), it is said again when the
       copy stands there again. */
    if (!play.at_rest || !settled_near(e->body, p, q, play.position, play.rotation)) {
        if (e->confirmed) {
            sync_authority_rest_unsaid(&s->authority, body_sync_id_make(slot, a->generation));
        }
        e->confirmed = false;
    }
    /* No placement lands inside a body this side simulates (as No overlap keeps a driven copy
       out): the copy waits where it is drawn until its pose is clear, within place_waits' bound. */
    bool placing = play.jumped || !e->placed || !reachable || rest_off;
    if (!placing) {
        e->place_wait = 0;
    }
    if (placing && place_waits(s, e, play.position, play.rotation)) {
        if (!dynamic && b3Body_IsAwake(e->body)) {
            stop(e->body);
        }
        return;
    }
    if (placing) {
        if (!play.jumped && reachable && !handed && (play.at_rest || rest_hold)) {
            settle_at(s, e, p, q, play.position, play.rotation);
        } else {
            place(s, e, play.position, play.rotation);
        }
        e->rest_set = play.at_rest;
        e->handover = e->handover && !handed;
        memset(e->carried_fix, 0, sizeof(e->carried_fix));
        if (dynamic && !play.at_rest) {
            set_copy_motion(s, e->body, play.velocity, play.angular);
        } else {
            stop(e->body);
        }
        confirm_rest(s, slot, &play);
        return;
    }
    if (play.at_rest) {
        stop(e->body);
        confirm_rest(s, slot, &play);
        return;
    }
    if (dynamic) {
        /* A light corrected copy whose owner rests within a step of the copy grid of where it lies here
           stays as this world settled it: the owner's exact rest pose replacing its rounded one
           would be a correction of millimetres at a step's speed into the bodies it lies on. */
        if (kind == SYNC_HOLD_CORRECTED && e->light && owner_rests && sqrtf(home_e[0] * home_e[0] + home_e[1] * home_e[1] + home_e[2] * home_e[2]) <= SYNC_SOFT_HOLD_M &&
            sqrtf(home_r[0] * home_r[0] + home_r[1] * home_r[1] + home_r[2] * home_r[2]) <= SYNC_SOFT_HOLD_RAD) {
            return;
        }
        float v[3], w[3];
        if (agent_pressed(s, e, a, p, q, &play)) {
            stop(e->body);
            return;
        }
        sync_drive_dynamic(p, q, &play, s->dt, v, w);
        if (settling) {
            cap_flight(s, e->body, sqrtf(play.velocity[0] * play.velocity[0] + play.velocity[1] * play.velocity[1] + play.velocity[2] * play.velocity[2]), v);
        }
        set_copy_motion(s, e->body, v, w);
        for (int i = 0; i < 3; i++) {
            e->carried_fix[i] = settling ? v[i] - play.velocity[i] : 0.0f;
        }
        /* Locked axes ignore a spin: their part of the owner's rotation is set, as the owner sets
           it; the free axes follow the spin above. */
        float turned[4];
        uint8_t locked = (uint8_t)((locks_bits(locks) >> 3) & 7u);
        if (locked && sync_drive_locked_turn(q, play.rotation, locked, turned)) {
            b3Body_SetTransform(e->body, (b3Vec3){p[0], p[1], p[2]}, quat_of(turned));
        }
    } else if (play.frozen || (rest_hold && grid_step)) {
        /* A still, awake owner's pose is rounded to the copy grid and wanders by a step of it: a
           copy in the rest hold stays where it is until the owner is a step away. */
        if (b3Body_IsAwake(e->body)) {
            stop(e->body);
        }
    } else if (rest_hold && !s->plant_hold_sweep) {
        /* A step of its resting owner is a placement, never a kinematic sweep: swept, the step's
           velocity drags what lies on the copy (3.4 mm in a tick is 0.2 m/s) and wakes it. */
        hold_step(s, e, p, q, play.position, play.rotation);
        stop(e->body);
    } else {
        b3Body_SetTargetTransform(e->body, (b3WorldTransform){{play.position[0], play.position[1], play.position[2]}, quat_of(play.rotation)}, s->dt, true);
    }
}

static void mark(marking_t *m, b3BodyId body) {
    uint32_t slot = hash_get(m->s, body);
    entry_t *e = slot < BODY_SYNC_BODIES_MAX ? &m->s->entries[slot] : NULL;
    if (e && e->light && m->own) {
        e->marked_own = m->s->now + 1u;
    }
    if (e && e->light && e->marked != m->s->now + 1u) {
        e->marked = m->s->now + 1u;
        m->queue[m->count++] = (uint16_t)slot;
    }
}

static bool meet_near(b3ShapeId shape, void *context) {
    body_sync_t *s = context;
    uint32_t slot = hash_get(s, b3Shape_GetBody(shape));
    if (slot < BODY_SYNC_BODIES_MAX) {
        s->entries[slot].met = s->now + 1u;
    }
    return true;
}

static bool mark_near(b3ShapeId shape, void *context) {
    mark(context, b3Shape_GetBody(shape));
    return true;
}

/* Which bodies this side simulates move only as a correction moved them. A correction sets a body
   on a pose (a copy's settle or hold step, a body of this side's set on its rest pose), which
   shoves what lies on or against it out of the overlap; taken for this side's motion that shove
   would turn a held copy soft, mark a pile, or take a body (interact). A body shoved by a contact
   moves no faster than the surface that moves it, so one touching a body corrected for the last
   step and no faster than that correction's fastest point as a sweep is shoved, and so on through
   what it shoves in turn. The mark lasts while its motion stays within the shove's speed, which is
   the residual motion the shove left decaying over the next steps; faster, this side moves it
   again, and it counts. A side contact is counted too: a step that shoves a neighbour also spins
   it. A character, or a body one carries, has no residual motion to excuse: its agent drives it
   every step, so its mark lasts only the step of the shove: kept, a walk slowed by the copy it
   presses (a resting copy is a wall for a step) stays under the shove's speed, and the press it
   makes is ignored for as long as the wall holds it. Run after the step, before anything reads
   this side's motion. */
static float motion_speed(b3BodyId body, float *extent_out) {
    b3Vec3 v = b3Body_GetLinearVelocity(body), w = b3Body_GetAngularVelocity(body);
    b3AABB box = b3Body_ComputeAABB(body);
    b3Vec3 half = {0.5f * (box.upperBound.x - box.lowerBound.x), 0.5f * (box.upperBound.y - box.lowerBound.y), 0.5f * (box.upperBound.z - box.lowerBound.z)};
    float extent = b3Length(half);
    if (extent_out) {
        *extent_out = extent;
    }
    return b3Length(v) + b3Length(w) * extent;
}

static void note_shoves(body_sync_t *s, uint32_t step) {
    marking_t *m = &s->marking;
    m->count = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &s->entries[slot];
        if (!s->authority.bodies[slot].bound || !b3Body_IsValid(e->body)) {
            continue;
        }
        const sync_authority_body_t *a = &s->authority.bodies[slot];
        bool agent_driven = !s->plant_shove_kept_on_agents && (e->body_class == BODY_SYNC_CLASS_CHARACTER || a->holder != BODY_SYNC_ID_NONE);
        if (e->shoved && (s->plant_shove_forgotten || agent_driven || !b3Body_IsAwake(e->body) || !sync_authority_local(&s->authority, a) ||
                          motion_speed(e->body, NULL) > e->shove_speed)) {
            e->shoved = false;
        }
        if (e->corrected_step == step || e->shoved) {
            m->queue[m->count++] = (uint16_t)slot;
        }
    }
    for (uint32_t k = 0; k < m->count; k++) {
        const entry_t *u = &s->entries[m->queue[k]];
        float drag = u->corrected_step == step ? u->corrected_speed : 0.0f;
        drag = u->shoved && u->shove_speed > drag ? u->shove_speed : drag;
        b3ContactData contacts[16];
        int n = b3Body_GetContactData(u->body, contacts, 16);
        for (int i = 0; i < n; i++) {
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
                continue;
            }
            b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
            uint32_t other = hash_get(s, B3_ID_EQUALS(a, u->body) ? b : a);
            entry_t *o = other < BODY_SYNC_BODIES_MAX ? &s->entries[other] : NULL;
            if (!o || o->shoved || o->corrected_step == step || !s->authority.bodies[other].bound ||
                !sync_authority_local(&s->authority, &s->authority.bodies[other]) || b3Body_GetType(o->body) != b3_dynamicBody ||
                !b3Body_IsAwake(o->body)) {
                continue;
            }
            /* Only a still body is set going by it: one already moving (a character walking into
               a copy the correction then sets back) moves on its own account. */
            float speed = motion_speed(o->body, NULL);
            if (drag > 0.0f && speed <= drag && o->collect_speed <= SYNC_SOFT_TOUCH_SPEED) {
                o->shoved = true;
                o->shove_speed = drag;
                m->queue[m->count++] = (uint16_t)other;
            }
        }
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &s->entries[slot];
        e->collect_speed = s->authority.bodies[slot].bound && b3Body_IsValid(e->body) ? motion_speed(e->body, NULL) : 0.0f;
    }
}

/* Every moving body (this side's own, soft copies set going, a copy in flight) marks the light
   copies within reach of its next steps, and through them every light copy they touch: those
   leave the rest hold before the contact, so a pile meets what comes at it as one simulated
   whole, never with a kinematic neighbour as a wall. */
/* What this side simulates that moved since the last apply: what its step moved (Box3D's move
   events, the game's unbound bodies among them) and every bound body of its own whose pose changed
   (set by the caller between steps). A body the game set by transform, unbound, moves unseen. */
static void gather_movers(body_sync_t *s) {
    s->mover_count = 0;
    s->movers_over = false;
    b3BodyEvents events = b3World_GetBodyEvents(s->config.world);
    for (int i = 0; i < events.moveCount && !s->movers_over; i++) {
        b3BodyId body = events.moveEvents[i].bodyId;
        if (!b3Body_IsValid(body)) {
            continue; /* destroyed by the caller since its step */
        }
        uint32_t slot = hash_get(s, body);
        if (slot < BODY_SYNC_BODIES_MAX && !sync_authority_local(&s->authority, &s->authority.bodies[slot])) {
            continue;
        }
        s->movers_over = s->mover_count == MOVERS_MAX;
        if (!s->movers_over) {
            s->movers[s->mover_count++] = b3Body_ComputeAABB(body);
        }
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX && !s->movers_over; slot++) {
        entry_t *e = &s->entries[slot];
        if (!s->authority.bodies[slot].bound || !b3Body_IsValid(e->body) || !sync_authority_local(&s->authority, &s->authority.bodies[slot])) {
            continue;
        }
        float p[3], q[4];
        pose_now(e->body, p, q);
        const float at[7] = {p[0], p[1], p[2], q[0], q[1], q[2], q[3]};
        if (memcmp(at, e->local_at, sizeof(at)) != 0) {
            memcpy(e->local_at, at, sizeof(at));
            s->movers_over = s->mover_count == MOVERS_MAX;
            if (!s->movers_over) {
                s->movers[s->mover_count++] = b3Body_ComputeAABB(e->body);
            }
        }
    }
}

static void mark_reached(body_sync_t *s) {
    if (s->config.light_mass_max <= 0.0f || sync_authority_is_host(&s->authority)) {
        return;
    }
    marking_t *m = &s->marking;
    m->s = s;
    m->count = 0;
    m->whole = false;
    m->own = false;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &s->entries[slot];
        if (!s->authority.bodies[slot].bound || !b3Body_IsValid(e->body) || !b3Body_IsAwake(e->body) || b3Body_GetType(e->body) == b3_staticBody) {
            continue;
        }
        /* A soft copy marks only while something of this side's set it going (its pause): moved
           by the pull it is the correction, and marking from it would keep a whole pile soft and
           pulling, never resting, around a heroine who stands in it. */
        if (e->soft && e->copy_mode && e->soft_state.pause == 0) {
            continue;
        }
        /* A copy in the rest hold moves only on its owner's still or creeping pose, closing a step
           of the copy grid in one tick (0.2 m/s): no motion of this side's, and taken for one it
           would turn the resting heap soft around it. */
        if (e->rest_held && e->copy_mode) {
            continue;
        }
        b3Vec3 v = b3Body_GetLinearVelocity(e->body), w = b3Body_GetAngularVelocity(e->body);
        b3AABB box = b3Body_ComputeAABB(e->body);
        b3Vec3 half = {0.5f * (box.upperBound.x - box.lowerBound.x), 0.5f * (box.upperBound.y - box.lowerBound.y), 0.5f * (box.upperBound.z - box.lowerBound.z)};
        float reach, extent = sqrtf(half.x * half.x + half.y * half.y + half.z * half.z);
        if (!sync_soft_mover((const float[3]){v.x, v.y, v.z}, (const float[3]){w.x, w.y, w.z}, extent, s->dt, &reach)) {
            continue;
        }
        bool own = sync_authority_local(&s->authority, &s->authority.bodies[slot]);
        if (own && e->shoved) {
            continue;
        }
        m->whole = m->whole || !(e->soft && e->copy_mode);
        m->own = own;
        b3AABB step = box;
        box.lowerBound = (b3Vec3){box.lowerBound.x - reach, box.lowerBound.y - reach, box.lowerBound.z - reach};
        box.upperBound = (b3Vec3){box.upperBound.x + reach, box.upperBound.y + reach, box.upperBound.z + reach};
        b3World_OverlapAABB(s->config.world, box, b3DefaultQueryFilter(), mark_near, m);
        float meet = (b3Length(v) + b3Length(w) * extent) * s->dt + SYNC_SOFT_TOUCH_M;
        step.lowerBound = (b3Vec3){step.lowerBound.x - meet, step.lowerBound.y - meet, step.lowerBound.z - meet};
        step.upperBound = (b3Vec3){step.upperBound.x + meet, step.upperBound.y + meet, step.upperBound.z + meet};
        b3World_OverlapAABB(s->config.world, step, b3DefaultQueryFilter(), meet_near, s);
    }
    m->own = false;
    for (uint32_t k = 0; k < m->count; k++) {
        b3ContactData contacts[16];
        b3BodyId body = s->entries[m->queue[k]].body;
        int n = b3Body_GetContactData(body, contacts, 16);
        for (int i = 0; i < n; i++) {
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
                continue;
            }
            /* Two pinned copies meet as two kinematic ones would not: a walk through their contact
               would turn a resting heap soft whole from a soft copy's touch. */
            b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
            uint32_t sa = hash_get(s, a), sb = hash_get(s, b);
            if (sa < BODY_SYNC_BODIES_MAX && sb < BODY_SYNC_BODIES_MAX && s->entries[sa].pinned && s->entries[sb].pinned) {
                continue;
            }
            mark(m, a);
            mark(m, b);
        }
        /* Held copies share no walk (kinematic ones no contacts, pinned ones none passed between
           them): their neighbours are found by touch distance,
           so the whole resting heap turns soft at once, as the host's island wakes whole. Only a
           walk a real mover started does so: a soft copy moves by the pull or by settling as it
           leaves the hold, and a heap it woke whole would settle the same way again, never at
           rest. */
        if (m->whole && (b3Body_GetType(body) == b3_kinematicBody || m->s->entries[m->queue[k]].pinned)) {
            b3AABB box = b3Body_ComputeAABB(body);
            box.lowerBound = (b3Vec3){box.lowerBound.x - SYNC_SOFT_TOUCH_M, box.lowerBound.y - SYNC_SOFT_TOUCH_M, box.lowerBound.z - SYNC_SOFT_TOUCH_M};
            box.upperBound = (b3Vec3){box.upperBound.x + SYNC_SOFT_TOUCH_M, box.upperBound.y + SYNC_SOFT_TOUCH_M, box.upperBound.z + SYNC_SOFT_TOUCH_M};
            b3World_OverlapAABB(s->config.world, box, b3DefaultQueryFilter(), mark_near, m);
        }
    }
}

/* A throw leaves its thrower's hand inside her reach: on another side her copy and the throw's play
   from different states, and one would strike the other. Each side keeps a throw (released in
   flight, SYNC_SOFT_FLIGHT_SPEED or faster) off its last carrier until it has travelled her radius
   and its own half-diagonal, each with Box3D's speculative distance, at its release speed: at the
   flight's 4 m/s floor about 0.61 m for a 0.3 m capsule and a 0.3 m box, 10 ticks; a drop is met
   as any body. */
static void release_filters(body_sync_t *s) {
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        const sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        if (b3Joint_IsValid(e->release_filter) && (!a->bound || s->now >= e->release_end)) {
            b3DestroyJoint(e->release_filter, false);
            e->release_filter = b3_nullJointId;
        }
        if (!a->bound || !b3Body_IsValid(e->body)) {
            e->carrier = BODY_SYNC_ID_NONE;
            continue;
        }
        bool local = sync_authority_local(&s->authority, a);
        body_sync_id_t holder = local || !a->has_in ? a->holder : a->in_holder;
        uint8_t hold = local || !a->has_in ? a->hold : a->in_hold;
        if (holder != BODY_SYNC_ID_NONE) {
            e->carrier = holder;
            continue;
        }
        body_sync_id_t carrier = e->carrier;
        if (hold == BODY_SYNC_HOLD_UNTIL_RELEASE) {
            continue; /* let go, its throw's hold not yet heard */
        }
        e->carrier = BODY_SYNC_ID_NONE;
        const sync_authority_body_t *c = sync_authority_body_const(&s->authority, carrier);
        if (hold != BODY_SYNC_HOLD_UNTIL_SETTLED || !c || b3Joint_IsValid(e->release_filter)) {
            continue;
        }
        b3BodyId her = s->entries[body_sync_id_slot(carrier)].body;
        b3Vec3 v = b3Body_GetLinearVelocity(e->body);
        /* A copy's own velocity is its drive's catching up; the throw's is its owner's. */
        float speed = local ? sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) : e->owner_speed;
        if (!b3Body_IsValid(her) || !(speed >= SYNC_SOFT_FLIGHT_SPEED)) {
            continue;
        }
        /* Box3D's shape bounds carry its speculative distance on every side. */
        b3AABB hb = b3Body_ComputeAABB(her), bb = b3Body_ComputeAABB(e->body);
        float radius = 0.5f * fmaxf(hb.upperBound.x - hb.lowerBound.x, hb.upperBound.z - hb.lowerBound.z);
        b3Vec3 d = {bb.upperBound.x - bb.lowerBound.x, bb.upperBound.y - bb.lowerBound.y, bb.upperBound.z - bb.lowerBound.z};
        float clear = radius + 0.5f * sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        b3FilterJointDef def = b3DefaultFilterJointDef();
        def.base.bodyIdA = e->body;
        def.base.bodyIdB = her;
        e->release_filter = b3CreateFilterJoint(s->config.world, &def);
        e->release_end = s->now + (uint32_t)ceilf(clear / (speed * s->dt));
    }
}

void body_sync_apply(body_sync_t *s, uint32_t tick) {
    s->now = tick;
    s->authority.now = tick;
    s->applies++;
    sync_authority_expire_claims(&s->authority, s->config.tick_hz);
    sync_playback_advance(&s->playback, tick);
    mark_reached(s);
    gather_movers(s);
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        if (!a->bound || !b3Body_IsValid(e->body)) {
            continue;
        }
        if (!s->plant_offset_holds) {
            sync_offset_decay(&e->offset, s->dt);
        }
        /* The glide is over once what is left of the hand-back is inside the layer's dead zone. */
        const float *o = e->offset.position;
        if (e->lost_glide && (sync_authority_local(&s->authority, a) || sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) < SYNC_SOFT_DEAD_M)) {
            e->lost_glide = false;
        }
        if (sync_authority_local(&s->authority, a)) {
            if (e->copy_mode || a->resume) {
                resume(s, slot, e->copy_mode);
            }
            e->shown = true; /* its pose is drawn from here on */
            if (e->took && e->took_pending && !a->claim_pending) {
                /* The claim was granted while it simulated: what the owner sent until now, its
                   state before the grant, is stale from here on. */
                e->took_pending = false;
                e->took_any = sync_playback_newest(&s->playback, (uint16_t)slot, &e->took_tick) || e->took_any;
            }
            continue;
        }
        drive_copy(s, slot);
        e->shown = true; /* drawn from its first apply on, a soft start too: later moves go to the offset */
    }
    release_filters(s);
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &s->entries[slot];
        if (s->authority.bodies[slot].bound && b3Body_IsValid(e->body)) {
            b3Vec3 v = b3Body_GetLinearVelocity(e->body), w = b3Body_GetAngularVelocity(e->body);
            e->step_v[0] = v.x, e->step_v[1] = v.y, e->step_v[2] = v.z;
            e->step_w[0] = w.x, e->step_w[1] = w.y, e->step_w[2] = w.z;
        }
    }
}

/* Whether this side may take `other` (sync_policy_takes without the agent): a body of its own
   owned by interaction, or a free light body of the host's. */
static bool takable_here(const body_sync_t *s, b3BodyId other) {
    uint32_t slot = hash_get(s, other);
    if (slot >= BODY_SYNC_BODIES_MAX) {
        return false;
    }
    const sync_authority_body_t *a = &s->authority.bodies[slot];
    if (!a->bound || !a->takable) {
        return false;
    }
    if (sync_authority_local(&s->authority, a)) {
        return a->hold == BODY_SYNC_HOLD_UNTIL_REST || (a->seat == BODY_SYNC_SEAT_HOST && a->holder == BODY_SYNC_ID_NONE);
    }
    uint8_t hold = a->has_in ? a->in_hold : a->hold;
    body_sync_id_t holder = a->has_in ? a->in_holder : a->holder;
    bool kinematic = copy_kinematic(s, slot);
    return a->seat == BODY_SYNC_SEAT_HOST && hold == BODY_SYNC_HOLD_UNTIL_RELEASE && holder == BODY_SYNC_ID_NONE && !kinematic;
}

/* A begin-touch of `body` with a body that is neither static nor `ignore`; *untakable when one of
   them is a body this side may not take. */
static bool touched_moving(const body_sync_t *s, const b3ContactEvents *events, b3BodyId body, b3BodyId ignore, bool *untakable) {
    bool any = false;
    *untakable = false;
    for (int i = 0; i < events->beginCount; i++) {
        b3ShapeId a = events->beginEvents[i].shapeIdA, b = events->beginEvents[i].shapeIdB;
        if (!b3Shape_IsValid(a) || !b3Shape_IsValid(b)) {
            continue;
        }
        b3BodyId ba = b3Shape_GetBody(a), bb = b3Shape_GetBody(b);
        b3BodyId other;
        if (B3_ID_EQUALS(ba, body)) {
            other = bb;
        } else if (B3_ID_EQUALS(bb, body)) {
            other = ba;
        } else {
            continue;
        }
        if (b3Body_GetType(other) != b3_staticBody && !B3_ID_EQUALS(other, ignore)) {
            any = true;
            *untakable = *untakable || !takable_here(s, other);
        }
    }
    return any;
}

static void holder_fields(sync_rare_t *rare, body_sync_id_t holder) {
    if (holder == BODY_SYNC_ID_NONE) {
        rare->holder_slot = BODY_SYNC_BODIES_MAX;
        rare->holder_generation_low = 0;
    } else {
        rare->holder_slot = (uint16_t)body_sync_id_slot(holder);
        rare->holder_generation_low = (uint8_t)(body_sync_id_generation(holder) & SYNC_GEN_MASK);
    }
}

/* A local body as the sender wants it: full precision, every rare group's value. */
/* Whether a local body rests at this pose. Box3D keeps a body asleep while the game moves it by
   transform (a carried body: kinematic, set to its hold point every tick, no velocity), so its
   sleep is rest only while the body stays within the stillness bounds of the pose it fell asleep
   at; one moved past them is awake, or the sender would stop at its rest pose and the peers
   would show it left behind. */
static bool body_rests(const body_sync_t *s, entry_t *e, const float position[3], const float rotation[4]) {
    if (b3Body_IsAwake(e->body)) {
        memcpy(e->sleep_at, position, sizeof(e->sleep_at));
        memcpy(e->sleep_turn, rotation, sizeof(e->sleep_turn));
        e->sleep_anchored = true;
        return false;
    }
    if (s->plant_transform_sleep) {
        return true;
    }
    float dx = position[0] - e->sleep_at[0], dy = position[1] - e->sleep_at[1], dz = position[2] - e->sleep_at[2];
    float dot = fabsf(rotation[0] * e->sleep_turn[0] + rotation[1] * e->sleep_turn[1] + rotation[2] * e->sleep_turn[2] + rotation[3] * e->sleep_turn[3]);
    bool near = e->sleep_anchored && sqrtf(dx * dx + dy * dy + dz * dz) <= SYNC_POLICY_QUIET_M && dot >= cosf(0.5f * SYNC_POLICY_QUIET_RAD);
    if (!near) {
        memcpy(e->sleep_at, position, sizeof(e->sleep_at));
        memcpy(e->sleep_turn, rotation, sizeof(e->sleep_turn));
        e->sleep_anchored = true;
    }
    return near;
}

/* The pose a rest record of this state decodes to, bit for bit: the sim grid, taken to the pose
   that encodes to itself, so the owner's world and every copy of it hold the same numbers. */
static bool rest_pose_of(const body_sync_t *s, const sync_record_t *state, float at[7]) {
    sync_record_t r = *state;
    r.sim = true;
    r.at_rest = true;
    r.rare.groups = 0;
    for (int pass = 0; pass < 4; pass++) {
        if (!sync_codec_limit(&s->codec, &r)) {
            return false;
        }
        const float was[7] = {r.position[0], r.position[1], r.position[2], r.rotation[0], r.rotation[1], r.rotation[2], r.rotation[3]};
        sync_codec_quantize(&s->codec, &r);
        memcpy(at, r.position, 3 * sizeof(float));
        memcpy(at + 3, r.rotation, 4 * sizeof(float));
        if (memcmp(at, was, sizeof(was)) == 0) {
            return true;
        }
    }
    return true;
}

/* Set in a collect, after the step: the move acts in the next one. */
static void set_on_rest(const body_sync_t *s, entry_t *e) {
    float p[3], q[4];
    pose_now(e->body, p, q);
    if (memcmp(p, e->rest_at, sizeof(p)) != 0 || memcmp(q, e->rest_at + 3, sizeof(q)) != 0) {
        note_correction(s, e, p, q, e->rest_at, e->rest_at + 3, s->now + 1u);
        b3Body_SetTransform(e->body, (b3Vec3){e->rest_at[0], e->rest_at[1], e->rest_at[2]}, quat_of(e->rest_at + 3));
    }
    stop(e->body);
}

static bool within_rest_drift(const entry_t *e, const float p[3], const float q[4]) {
    return settled_near(e->body, p, q, e->rest_at, e->rest_at + 3);
}

/* Under authority following interaction, where bodies change hands at rest, a free dynamic body
   this side owns that goes out at rest is set, as its rest begins, on the pose its rest record
   decodes to, its velocities nil, and goes out as that pose while the rest lasts: the peers hold
   those very numbers, and a guest's return sets it there again (rest_return), so a hand-over at
   rest moves nothing on either side. Its own physics goes on meanwhile; once it has moved further
   than its solver settles a pose so set (REST_HOLD_DRIFT_M) the rest ends, and the next one is
   quantized anew under a new episode (rest_since, the stamp the host's word echoes): a new stamp
   is a new rest to send (sync_sender), so a word always comes for the episode the body is in.
   Outside the config box it is no rest: set on a pose clamped into the box it
   would jump. Under the host's authority nothing goes back at rest, and
   set on the grid as they fell asleep the host's bodies shifted what its guests' copies show of a
   loaded heap measurably (`load_overflow`: 20 steps against 13). */
static void hold_own_rest(body_sync_t *s, uint32_t slot, sync_body_input_t *in) {
    sync_authority_body_t *a = &s->authority.bodies[slot];
    entry_t *e = &s->entries[slot];
    sync_record_t *r = &in->state;
    bool inside = true;
    for (int i = 0; i < 3; i++) {
        inside = inside && r->position[i] >= s->config.bounds_min[i] && r->position[i] <= s->config.bounds_max[i];
    }
    const float now[7] = {r->position[0], r->position[1], r->position[2], r->rotation[0], r->rotation[1], r->rotation[2], r->rotation[3]};
    /* Only a rest under way keeps its pose and episode within the bound; a new rest is quantized
       anew. Kept as an anchor across a wake, the pose was measured worse: a body set back up to the
       bound as it fell asleep again broke a resting pile's rest (`layer_nudge` at 300 ms, 24 seeds:
       15 failures against 7 without). */
    bool near = e->rest_own && within_rest_drift(e, r->position, r->rotation);
    if (s->authority.mode != SYNC_POLICY_INTERACTION || !in->asleep || a->holder != BODY_SYNC_ID_NONE || b3Body_GetType(e->body) != b3_dynamicBody ||
        (!inside && !s->plant_rest_out_of_box)) {
        e->rest_own = false;
        e->rest_known = e->rest_known && memcmp(now, e->rest_at, sizeof(now)) == 0;
        return;
    }
    if (e->rest_own && !near) {
        e->rest_own = false;
        e->rest_known = false;
        in->asleep = false;
        return;
    }
    /* A guest's episode also ends with the ownership or hold it was heard under. */
    bool episode = !near || (!is_host(s) && sync_authority_local(&s->authority, a) && a->hold == BODY_SYNC_HOLD_UNTIL_REST && !a->rest_episode_known);
    if (episode) {
        float at[7];
        if (near) {
            memcpy(at, e->rest_at, sizeof(at));
        } else if (s->plant_rest_unquantized) {
            memcpy(at, r->position, 3 * sizeof(float));
            memcpy(at + 3, r->rotation, 4 * sizeof(float));
        } else if (!rest_pose_of(s, r, at)) {
            return;
        }
        memcpy(e->rest_at, at, sizeof(at));
        e->rest_known = true;
        e->rest_since = s->now;
        if (!is_host(s) && sync_authority_local(&s->authority, a) && a->hold == BODY_SYNC_HOLD_UNTIL_REST) {
            sync_authority_rest_episode(a, s->now);
        }
    }
    if (!e->rest_own) {
        e->rest_own = true;
        set_on_rest(s, e);
    }
    memcpy(r->position, e->rest_at, 3 * sizeof(float));
    memcpy(r->rotation, e->rest_at + 3, 4 * sizeof(float));
    memset(r->velocity, 0, sizeof(r->velocity));
    memset(r->angular, 0, sizeof(r->angular));
    r->rest_stamped = true;
    r->rest_stamp = e->rest_since;
}

static void read_local(body_sync_t *s, uint32_t slot, sync_body_input_t *in) {
    sync_authority_body_t *a = &s->authority.bodies[slot];
    entry_t *e = &s->entries[slot];
    b3Vec3 v = b3Body_GetLinearVelocity(e->body);
    b3Vec3 w = b3Body_GetAngularVelocity(e->body);
    bool kinematic = b3Body_GetType(e->body) == b3_kinematicBody;
    uint8_t locks = locks_bits(b3Body_GetMotionLocks(e->body));
    sync_authority_note_motion(&s->authority, a, kinematic, locks);
    sync_record_t *r = &in->state;
    memset(r, 0, sizeof(*r));
    r->slot = (uint16_t)slot;
    r->generation_low = (uint8_t)(a->generation & SYNC_GEN_MASK);
    pose_now(e->body, r->position, r->rotation);
    r->velocity[0] = v.x;
    r->velocity[1] = v.y;
    r->velocity[2] = v.z;
    r->angular[0] = w.x;
    r->angular[1] = w.y;
    r->angular[2] = w.z;
    r->rare.kinematic = kinematic;
    r->rare.base_kinematic = a->base_kinematic;
    r->rare.locks = locks;
    r->rare.flags = a->flags;
    r->rare.seat = a->seat;
    r->rare.number = a->number;
    r->rare.hold = a->hold;
    holder_fields(&r->rare, a->holder);
    r->rare.data_size = a->data_size;
    memcpy(r->rare.data, a->data, sizeof(r->rare.data));
    r->rare.number = sync_authority_declared_number(&s->authority, a);
    r->origin.number = r->rare.number;
    in->present = true;
    /* A quiet body owned by interaction goes out as a rest pose though awake (a pile leaning on a
       character never sleeps): the pose the host continues from at its release. */
    in->asleep = body_rests(s, e, r->position, r->rotation) || (!is_host(s) && a->hold == BODY_SYNC_HOLD_UNTIL_REST && e->quiet);
    hold_own_rest(s, slot, in);
    in->held = a->holder != BODY_SYNC_ID_NONE;
    in->flying = a->hold == BODY_SYNC_HOLD_UNTIL_SETTLED;
    in->character = e->body_class == BODY_SYNC_CLASS_CHARACTER;
}

/* Host: a guest's body relayed to the other guests from the state that guest sent, stamped
   with its age so it plays on that guest's timeline; too old a state is not relayed, nor one of
   an earlier owner or number, which would go out stamped as the owner's now. */
static void read_relayed(body_sync_t *s, uint32_t slot, uint32_t tick, sync_body_input_t *in) {
    const sync_authority_body_t *a = &s->authority.bodies[slot];
    const sync_received_t *got = &s->receiver.bodies[slot];
    uint32_t arrived = 0;
    if (got->from != a->seat || s->entries[slot].in_number != a->number ||
        !sync_playback_line_tick(&s->playback, got->from, got->tick, &arrived)) {
        return;
    }
    int32_t age = (int32_t)(tick - arrived);
    if (age < 0 || age > SYNC_RELAY_AGE_MAX) {
        return;
    }
    in->state = got->newest;
    in->state.slot = (uint16_t)slot;
    in->state.generation_low = (uint8_t)(a->generation & SYNC_GEN_MASK);
    in->state.origin = (sync_origin_t){.relayed = true, .seat = a->seat, .age = (uint8_t)age};
    memcpy(in->state.velocity, got->velocity, sizeof(got->velocity));
    memcpy(in->state.angular, got->angular, sizeof(got->angular));
    in->state.rare = got->rare;
    body_sync_authority_t now;
    sync_authority_describe(&s->authority, a, &now);
    in->state.rare.seat = now.seat;
    in->state.rare.number = now.number;
    in->state.origin.number = now.number;
    in->state.rare.hold = (uint8_t)now.hold;
    holder_fields(&in->state.rare, now.holder);
    in->state.rare.flags = (got->known & SYNC_RARE_FLAGS) ? got->rare.flags : 0;
    if (!(got->known & SYNC_RARE_MOTION)) {
        in->state.rare.kinematic = false;
        in->state.rare.base_kinematic = false;
        in->state.rare.locks = 0;
    }
    if (!(got->known & SYNC_RARE_DATA)) {
        in->state.rare.data_size = 0;
    }
    in->present = true;
    in->asleep = got->newest.at_rest;
    in->held = now.holder != BODY_SYNC_ID_NONE;
    in->flying = now.hold == BODY_SYNC_HOLD_UNTIL_SETTLED;
    in->character = s->entries[slot].body_class == BODY_SYNC_CLASS_CHARACTER;
}

/* An agent of this side's: a body it simulates that its player's action moves (its character,
   what it carries or threw, what it owns by interaction). */
static bool agent(const body_sync_t *s, uint32_t slot) {
    const sync_authority_body_t *a = &s->authority.bodies[slot];
    if (!sync_authority_local(&s->authority, a)) {
        return false;
    }
    return s->entries[slot].body_class == BODY_SYNC_CLASS_CHARACTER || a->holder != BODY_SYNC_ID_NONE || a->hold == BODY_SYNC_HOLD_UNTIL_SETTLED ||
           a->hold == BODY_SYNC_HOLD_UNTIL_REST;
}

/* Host: a body it took back goes on from its own simulation and counts as set going now. */
static void host_takes_back(body_sync_t *s, uint32_t slot, uint32_t tick) {
    entry_t *e = &s->entries[slot];
    /* The reclaim holds the body until rest on the host, so its resume goes on from the host's own
       simulation of it (resume). */
    if (sync_authority_reclaim(&s->authority, body_sync_id_make(slot, s->authority.bodies[slot].generation)) == BODY_SYNC_OK) {
        e->agent_tick = tick;
        e->rested = false;
        e->still.ticks = 0;
    }
}

/* Authority follows interaction (sync_policy.h): every agent's touching contacts, after the step.
   A guest takes the free light copies its agents set moving; the host marks its own as set going
   by it, and takes back a guest's body its agent touches. */
static void interact(body_sync_t *s, uint32_t tick) {
    if (s->authority.mode != SYNC_POLICY_INTERACTION) {
        return;
    }
    bool host = is_host(s);
    uint32_t owned = host ? 0u : sync_authority_owned(&s->authority, s->config.seat), taken = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &s->entries[slot];
        if (!s->authority.bodies[slot].bound || !b3Body_IsValid(e->body) || !b3Body_IsAwake(e->body) || !agent(s, slot)) {
            continue;
        }
        b3Vec3 v = b3Body_GetLinearVelocity(e->body), w = b3Body_GetAngularVelocity(e->body);
        b3AABB box = b3Body_ComputeAABB(e->body);
        b3Vec3 half = {0.5f * (box.upperBound.x - box.lowerBound.x), 0.5f * (box.upperBound.y - box.lowerBound.y), 0.5f * (box.upperBound.z - box.lowerBound.z)};
        float extent = sqrtf(half.x * half.x + half.y * half.y + half.z * half.z);
        float speed = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) + sqrtf(w.x * w.x + w.y * w.y + w.z * w.z) * extent;
        const sync_authority_body_t *ab = &s->authority.bodies[slot];
        /* Only a player's action confers authority. A body owned by interaction carries the action
           that set it going until it rests; what moves it after (a correction pushing it, a held
           copy's step) is nobody's action, until an agent's touch sets it going again. A body a
           held copy's step carries moves no faster than that step, as marking reads it. */
        bool owned_only = e->body_class != BODY_SYNC_CLASS_CHARACTER && ab->holder == BODY_SYNC_ID_NONE && ab->hold == BODY_SYNC_HOLD_UNTIL_REST;
        if (!s->plant_correction_takes && ((owned_only && e->rested) || e->shoved)) {
            continue;
        }
        /* A push from standstill counts for a character and what it carries, which the game moves
           after the apply; between bodies in a pile it would count their weight on each other. */
        bool pusher = e->body_class == BODY_SYNC_CLASS_CHARACTER || ab->holder != BODY_SYNC_ID_NONE;
        b3ContactData contacts[32];
        int n = b3Body_GetContactData(e->body, contacts, 32);
        for (int i = 0; i < n; i++) {
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
                continue;
            }
            uint32_t points = 0;
            for (int m = 0; m < contacts[i].manifoldCount; m++) {
                points += (uint32_t)contacts[i].manifolds[m].pointCount;
            }
            b3BodyId ba = b3Shape_GetBody(contacts[i].shapeIdA), bb = b3Shape_GetBody(contacts[i].shapeIdB);
            uint32_t other = hash_get(s, B3_ID_EQUALS(ba, e->body) ? bb : ba);
            if (points == 0 || other >= BODY_SYNC_BODIES_MAX || other == slot) {
                continue;
            }
            sync_authority_body_t *o = &s->authority.bodies[other];
            entry_t *oe = &s->entries[other];
            body_sync_id_t oid = body_sync_id_make(other, o->generation);
            bool pushed = pusher && sync_soft_pushed(approach_speed(s, &contacts[i], s->entries[other].body));
            /* A body it owns by interaction takes only what rests at its owner: a copy its owner
               moves was set going by someone else's action, and taking it on would hand a contested
               heap back and forth between two guests through the host, never letting it rest. */
            if (!host && !pusher && ab->holder == BODY_SYNC_ID_NONE && ab->hold == BODY_SYNC_HOLD_UNTIL_REST && !sync_authority_local(&s->authority, o) && !oe->owner_rests) {
                continue;
            }
            bool local = sync_authority_local(&s->authority, o);
            sync_policy_take_in_t t = {.mode = s->authority.mode,
                                       .host = host,
                                       .light = o->takable,
                                       .local = local,
                                       .owner_seat = o->seat,
                                       .owner_hold = local || !o->has_in ? o->hold : o->in_hold,
                                       .held = (local || !o->has_in ? o->holder : o->in_holder) != BODY_SYNC_ID_NONE,
                                       .owner_kinematic = !local && copy_kinematic(s, other),
                                       .agent_speed = speed,
                                       .pushed = pushed,
                                       .owned = owned,
                                       .taken = taken,
                                       .returned_pressed = oe->returned_pressed};
            if (local && o->hold == BODY_SYNC_HOLD_UNTIL_REST && (speed > SYNC_POLICY_AGENT_SPEED || pushed)) {
                oe->agent_tick = tick; /* still being set going: its age starts again */
                oe->rested = false;
            }
            if (host && !local) {
                sync_policy_reclaim_in_t r = {.mode = s->authority.mode,
                                              .priority = SYNC_POLICY_PRIORITY,
                                              .owner_seat = o->seat,
                                              .owner_hold = o->has_in ? o->in_hold : o->hold,
                                              .agent_speed = speed,
                                              .pushed = pushed};
                if (sync_policy_host_reclaims(&r)) {
                    host_takes_back(s, other, tick);
                }
            } else if (sync_policy_takes(&t)) {
                if (host) {
                    sync_authority_host_active(&s->authority, oid, true);
                    oe->agent_tick = tick;
                    oe->still.ticks = 0;
                    oe->rested = false;
                } else if (sync_authority_take(&s->authority, oid) == BODY_SYNC_OK) {
                    owned++;
                    taken++;
                    oe->agent_tick = tick;
                    oe->still.ticks = 0;
                    oe->rested = false;
                }
            }
        }
    }
}

/* Host: copies of two guests' bodies owned by interaction that touch (sync_policy_host_takes_contested). */
static void contest(body_sync_t *s, uint32_t tick) {
    if (s->authority.mode != SYNC_POLICY_INTERACTION || !is_host(s)) {
        return;
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        const sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        if (!a->bound || !b3Body_IsValid(e->body) || a->seat == BODY_SYNC_SEAT_HOST) {
            continue;
        }
        b3ContactData contacts[32];
        int n = b3Body_GetContactData(e->body, contacts, 32);
        for (int i = 0; i < n && a->seat != BODY_SYNC_SEAT_HOST; i++) {
            uint32_t points = 0;
            for (int m = 0; m < contacts[i].manifoldCount; m++) {
                points += (uint32_t)contacts[i].manifolds[m].pointCount;
            }
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB) || points == 0) {
                continue;
            }
            b3BodyId ba = b3Shape_GetBody(contacts[i].shapeIdA), bb = b3Shape_GetBody(contacts[i].shapeIdB);
            uint32_t other = hash_get(s, B3_ID_EQUALS(ba, e->body) ? bb : ba);
            if (other >= BODY_SYNC_BODIES_MAX || other == slot || !s->authority.bodies[other].bound) {
                continue;
            }
            const sync_authority_body_t *o = &s->authority.bodies[other];
            sync_policy_contest_in_t c = {.mode = s->authority.mode,
                                          .seat = a->seat,
                                          .other_seat = o->seat,
                                          .hold = a->has_in ? a->in_hold : a->hold,
                                          .other_hold = o->has_in ? o->in_hold : o->hold};
            if (sync_policy_host_takes_contested(&c)) {
                host_takes_back(s, slot, tick);
                host_takes_back(s, other, tick);
            }
        }
    }
}

/* Bodies owned by interaction that rest go back: a guest releases them once the host holds their
   rest pose, the host ends its own hold (sync_policy_returns_at_rest). */
/* One of this side's characters or the bodies they carry presses `body` (a contact that acted):
   those the game moves, whose lean is the player's, not a body's weight in a heap. */
static bool pressed_by_own_pusher(const body_sync_t *s, b3BodyId body) {
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(body, contacts, 16);
    for (int i = 0; i < n; i++) {
        if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB) || !acted(&contacts[i])) {
            continue;
        }
        b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
        uint32_t slot = hash_get(s, B3_ID_EQUALS(a, body) ? b : a);
        if (slot >= BODY_SYNC_BODIES_MAX) {
            continue;
        }
        const sync_authority_body_t *o = &s->authority.bodies[slot];
        if (o->bound && sync_authority_local(&s->authority, o) &&
            (s->entries[slot].body_class == BODY_SYNC_CLASS_CHARACTER || o->holder != BODY_SYNC_ID_NONE)) {
            return true;
        }
    }
    return false;
}

static void rest_return(body_sync_t *s, uint32_t tick) {
    if (s->authority.mode != SYNC_POLICY_INTERACTION) {
        return;
    }
    bool host = is_host(s);
    float farthest = 0.0f;
    for (uint8_t seat = 1; host && seat < s->config.seats; seat++) {
        float rtt = s->joined[seat] ? sync_sender_round_trip(&s->sender, seat) : 0.0f;
        farthest = rtt > farthest ? rtt : farthest;
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        const sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        e->quiet = false;
        if (e->returned_pressed && (!a->bound || !b3Body_IsValid(e->body) ||
                                    (sync_authority_local(&s->authority, a) && a->hold == BODY_SYNC_HOLD_UNTIL_REST) ||
                                    !pressed_by_own_pusher(s, e->body))) {
            e->returned_pressed = false;
        }
        if (!a->bound || !b3Body_IsValid(e->body) || !sync_authority_local(&s->authority, a) || a->hold != BODY_SYNC_HOLD_UNTIL_REST) {
            continue;
        }
        float p[3], q[4];
        pose_now(e->body, p, q);
        e->quiet = sync_policy_quiet(&e->still, p, q, !b3Body_IsAwake(e->body));
        e->rested = e->rested || e->quiet;
    }
    uint32_t released = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        if (!a->bound || !b3Body_IsValid(e->body) || !sync_authority_local(&s->authority, a) || a->hold != BODY_SYNC_HOLD_UNTIL_REST ||
            a->claim_pending) {
            continue;
        }
        /* A body this side carries is its agent's, moved by the game: it neither rests nor ages
           out while carried, and its age starts when the carrier lets go. */
        if (a->holder != BODY_SYNC_ID_NONE) {
            e->agent_tick = tick;
            e->rested = false;
            continue;
        }
        bool neighbours = true;
        b3ContactData contacts[32];
        int n = b3Body_GetContactData(e->body, contacts, 32);
        for (int i = 0; i < n && neighbours; i++) {
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
                continue;
            }
            b3BodyId ba = b3Shape_GetBody(contacts[i].shapeIdA), bb = b3Shape_GetBody(contacts[i].shapeIdB);
            uint32_t other = hash_get(s, B3_ID_EQUALS(ba, e->body) ? bb : ba);
            const sync_authority_body_t *o = other < BODY_SYNC_BODIES_MAX ? &s->authority.bodies[other] : NULL;
            if (o && other != slot && o->bound && sync_authority_local(&s->authority, o) && o->hold == BODY_SYNC_HOLD_UNTIL_REST) {
                neighbours = s->entries[other].quiet;
            }
        }
        float p[3], q[4];
        pose_now(e->body, p, q);
        bool out = false;
        for (int i = 0; i < 3; i++) {
            out = out || p[i] < s->config.bounds_min[i] || p[i] > s->config.bounds_max[i];
        }
        /* The rest the word names must still hold now: the step since the last collect may have
           moved the body past its drift bound, which ends that rest (hold_own_rest). */
        bool rest_holds = e->rest_own && (s->plant_release_drifted || within_rest_drift(e, p, q));
        sync_policy_rest_in_t r = {.host = host,
                                   .quiet = e->quiet,
                                   .neighbours_quiet = neighbours,
                                   .rest_acked = !host && rest_holds && sync_sender_rest_acked(&s->sender, BODY_SYNC_SEAT_HOST, (uint16_t)slot) &&
                                                 (s->plant_rest_unconfirmed || sync_authority_rest_confirmed(a, e->rest_since)),
                                   .age = tick - e->agent_tick,
                                   .out_of_box = out,
                                   .released = released,
                                   .round_trip_ticks = farthest};
        if (!sync_policy_returns_at_rest(&r)) {
            continue;
        }
        body_sync_id_t id = body_sync_id_make(slot, a->generation);
        e->returned_pressed = pressed_by_own_pusher(s, e->body);
        if (host) {
            sync_authority_host_active(&s->authority, id, false);
        } else if (sync_authority_release(&s->authority, id) == BODY_SYNC_OK) {
            released++;
            s->authority.returns_sent++;
            e->returned_at_rest = r.quiet && r.rest_acked;
            e->returned_leaned = !s->plant_return_drops_lean;
            /* Given up on the very pose the host confirmed: what its own step settled since is
               within REST_HOLD_DRIFT_M, set back so both worlds go on from one pose. */
            if (e->returned_at_rest) {
                set_on_rest(s, e);
            }
        }
    }
}

/* How a body of this side's (bound and local, or not bound at all) pressed a layer copy in the
   step: the game moves its bodies after the apply, so a push from standstill is stopped once by
   the rest hold and seen here, and a slow push keeps the copy soft while it lasts; a lean keeps
   a copy in flight soft (drive_copy). */
typedef enum pressed { PRESSED_NONE = 0, PRESSED_LEAN, PRESSED_PUSH } pressed_t;
static pressed_t pressed_by_this_side(const body_sync_t *s, b3BodyId body) {
    pressed_t pressed = PRESSED_NONE;
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(body, contacts, 16);
    for (int i = 0; i < n; i++) {
        if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
            continue;
        }
        b3BodyId a = b3Shape_GetBody(contacts[i].shapeIdA), b = b3Shape_GetBody(contacts[i].shapeIdB);
        b3BodyId pusher = B3_ID_EQUALS(a, body) ? b : a;
        if (b3Body_GetType(pusher) != b3_dynamicBody) {
            continue;
        }
        uint32_t slot = hash_get(s, pusher);
        if (slot < BODY_SYNC_BODIES_MAX && !sync_authority_local(&s->authority, &s->authority.bodies[slot])) {
            continue; /* a copy pushes nothing on its own account */
        }
        if (slot < BODY_SYNC_BODIES_MAX && s->entries[slot].shoved) {
            continue; /* nor does a correction's shove (note_shoves) */
        }
        /* A body this side owns by interaction leans on what it lies on with its weight; only its
           motion pushes, as only its motion takes (interact). */
        if (slot < BODY_SYNC_BODIES_MAX && s->entries[slot].body_class != BODY_SYNC_CLASS_CHARACTER &&
            s->authority.bodies[slot].holder == BODY_SYNC_ID_NONE && s->authority.bodies[slot].hold == BODY_SYNC_HOLD_UNTIL_REST) {
            if (speed_of(pusher) > SYNC_SOFT_TOUCH_SPEED) {
                return PRESSED_PUSH;
            }
            continue;
        }
        if (sync_soft_pushed(approach_speed(s, &contacts[i], body))) {
            return PRESSED_PUSH;
        }
        if (acted(&contacts[i])) {
            pressed = PRESSED_LEAN;
        }
    }
    return pressed;
}

/* A push reaches through a pile: every layer copy touching a pushed one, and on through them, is
   pressed too. Pulled back toward its owner's older pose it would be pushed into the body that
   presses and placed there again and again; pressed, its pull waits (sync_soft_decide). */
static void press_through(body_sync_t *s, uint32_t tick) {
    if (s->config.light_mass_max <= 0.0f || sync_authority_is_host(&s->authority)) {
        return;
    }
    marking_t *m = &s->marking;
    m->count = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        if (s->authority.bodies[slot].bound && s->entries[slot].pushed) {
            m->queue[m->count++] = (uint16_t)slot;
        }
    }
    for (uint32_t k = 0; k < m->count; k++) {
        b3ContactData contacts[16];
        int n = b3Body_GetContactData(s->entries[m->queue[k]].body, contacts, 16);
        for (int i = 0; i < n; i++) {
            if (!b3Shape_IsValid(contacts[i].shapeIdA) || !b3Shape_IsValid(contacts[i].shapeIdB)) {
                continue;
            }
            for (int side = 0; side < 2; side++) {
                uint32_t other = hash_get(s, b3Shape_GetBody(side ? contacts[i].shapeIdB : contacts[i].shapeIdA));
                entry_t *o = other < BODY_SYNC_BODIES_MAX ? &s->entries[other] : NULL;
                if (o && o->copy_mode && o->layer && (o->soft || o->rest_held) && !o->pushed) {
                    o->pushed = true;
                    o->marked = tick + 2u;
                    m->queue[m->count++] = (uint16_t)other;
                }
            }
        }
    }
}

void body_sync_collect(body_sync_t *s, uint32_t tick) {
    s->now = tick;
    s->authority.now = tick;
    note_shoves(s, tick);
    rest_return(s, tick);
    b3ContactEvents events = b3World_GetContactEvents(s->config.world);
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        sync_body_input_t *in = &s->inputs[slot];
        in->present = false;
        s->send_to[slot] = 0;
        if (!a->bound || !b3Body_IsValid(e->body)) {
            continue;
        }
        bool flying = sync_authority_local(&s->authority, a) && a->hold == BODY_SYNC_HOLD_UNTIL_SETTLED;
        e->flight_ticks = flying ? e->flight_ticks + 1u : 0u;
        if (flying) {
            const sync_authority_body_t *h = sync_authority_body_const(&s->authority, a->last_holder);
            b3BodyId ignore = h ? s->entries[body_sync_id_slot(a->last_holder)].body : b3_nullBodyId;
            bool untakable;
            bool touched = touched_moving(s, &events, e->body, ignore, &untakable);
            sync_authority_settle(&s->authority, body_sync_id_make(slot, a->generation), !b3Body_IsAwake(e->body), touched, untakable,
                                  e->flight_ticks);
            if (a->hold == BODY_SYNC_HOLD_UNTIL_REST) {
                e->agent_tick = tick;
                e->rested = false;
            }
        }
        pressed_t pressed = (e->rest_held || e->soft) && e->copy_mode ? pressed_by_this_side(s, e->body) : PRESSED_NONE;
        e->pushed = pressed == PRESSED_PUSH;
        e->leaned = pressed != PRESSED_NONE;
        if (e->pushed) {
            e->marked = tick + 2u; /* soft for the next apply, and kept soft while the push lasts */
        }
        if (e->soft && e->copy_mode && b3Body_IsAwake(e->body)) {
            b3Vec3 v = b3Body_GetLinearVelocity(e->body), w = b3Body_GetAngularVelocity(e->body), g = b3World_GetGravity(s->config.world);
            float k = b3Body_GetGravityScale(e->body) * s->dt;
            const float vv[3] = {v.x, v.y, v.z}, ww[3] = {w.x, w.y, w.z}, gg[3] = {g.x * k, g.y * k, g.z * k};
            e->soft_hit = sync_soft_hit(&e->soft_state, vv, ww, gg);
        }
        bool mine = sync_authority_local(&s->authority, a);
        bool have = s->receiver.bodies[slot].has;
        if (mine) {
            read_local(s, slot, in);
        } else if (is_host(s) && have) {
            read_relayed(s, slot, tick, in);
        }
        s->send_to[slot] = in->present ? sync_authority_route(&s->authority, slot, have) : 0u;
    }
    /* After the reads: a body taken now goes out from the next tick, once its resume has set it
       dynamic, never with the kinematic type its rest hold gave it here. */
    interact(s, tick);
    contest(s, tick);
    press_through(s, tick);
    sync_sender_tick(&s->sender, tick, s->inputs, s->send_to);
}

bool body_sync_write_state(body_sync_t *s, uint8_t seat, uint8_t *buffer, uint32_t capacity, uint32_t *size) {
    *size = 0;
    if (!seat_ok(s, seat) || !s->joined[seat] || (!is_host(s) && seat != BODY_SYNC_SEAT_HOST) || capacity < 64 || !buffer) {
        return false;
    }
    *size = sync_sender_write(&s->sender, seat, sync_authority_sends_sim(&s->authority), buffer, capacity);
    return *size > 0;
}

uint32_t body_sync_state_budget_min(const body_sync_t *s) {
    if (!s) {
        return 0;
    }
    uint64_t bits = (uint64_t)(s->config.seats + 1u) * s->codec.record_bits_max + 1u;
    uint64_t bytes = (bits + 7u) / 8u;
    return bytes < 64u ? 64u : (uint32_t)bytes;
}

void body_sync_state_sent(body_sync_t *s, uint8_t seat, uint32_t number) {
    if (seat < s->config.seats) {
        sync_sender_sent(&s->sender, seat, number);
        s->traffic[seat].packets_sent++;
    }
}

uint32_t body_sync_unresolved(const body_sync_t *s, uint8_t seat, uint32_t *numbers, uint32_t max) {
    return sync_sender_unresolved(&s->sender, seat, numbers, max);
}

void body_sync_resolve(body_sync_t *s, uint8_t seat, uint32_t number, bool arrived) { sync_sender_resolve(&s->sender, seat, number, arrived); }

bool body_sync_peek_record(const body_sync_t *s, uint8_t seat, uint8_t *buffer, uint32_t capacity, uint32_t *size) {
    *size = 0;
    if (seat >= s->config.seats || !buffer) {
        return false;
    }
    return sync_authority_peek(&s->authority, seat, buffer, capacity, size);
}

void body_sync_pop_record(body_sync_t *s, uint8_t seat) {
    if (seat >= s->config.seats) {
        return;
    }
    uint32_t size = sync_authority_pop(&s->authority, seat);
    if (size) {
        s->traffic[seat].sent_bytes[BODY_SYNC_TRAFFIC_AUTHORITY] += size;
        s->traffic[seat].records_sent++;
    }
}

bool body_sync_render_offset(const body_sync_t *s, body_sync_id_t id, float position[3], float rotation[4]) {
    if (!sync_authority_body_const(&s->authority, id)) {
        return false;
    }
    const sync_offset_t *o = &s->entries[body_sync_id_slot(id)].offset;
    memcpy(position, o->position, sizeof(o->position));
    memcpy(rotation, o->rotation, sizeof(o->rotation));
    return true;
}

bool body_sync_playback(const body_sync_t *s, body_sync_id_t id, double *owner_tick) {
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    if (!a) {
        return false;
    }
    if (sync_authority_local(&s->authority, a)) {
        *owner_tick = (double)s->now;
        return true;
    }
    /* A body that turned into a copy at a collect is drawn where this side simulated it until the
       next apply drives it, which also drops what its owner sent before a take: no playback yet. */
    if (!s->entries[body_sync_id_slot(id)].copy_mode) {
        return false;
    }
    return sync_playback_tick(&s->playback, (uint16_t)body_sync_id_slot(id), owner_tick);
}

bool body_sync_seat_playback(const body_sync_t *s, uint8_t seat, double *owner_tick) {
    if (seat >= s->config.seats) {
        return false;
    }
    if (seat == s->config.seat) {
        *owner_tick = (double)s->now;
        return true;
    }
    return sync_playback_seat_tick(&s->playback, seat, owner_tick);
}

bool body_sync_seat_line_tick(const body_sync_t *s, uint8_t seat, uint32_t owner_tick, uint32_t *host_tick) {
    if (!s || !host_tick || !is_host(s) || seat >= s->config.seats) {
        return false;
    }
    if (seat == s->config.seat) {
        *host_tick = owner_tick;
        return true;
    }
    return sync_playback_line_tick(&s->playback, seat, owner_tick, host_tick);
}

bool body_sync_is_predicted(const body_sync_t *s, body_sync_id_t id) {
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    return a && !sync_authority_local(&s->authority, a) && s->entries[body_sync_id_slot(id)].soft;
}

bool body_sync_is_pull_paused(const body_sync_t *s, body_sync_id_t id) {
    return body_sync_is_predicted(s, id) && s->entries[body_sync_id_slot(id)].soft_paused;
}

bool body_sync_lost_take(const body_sync_t *s, body_sync_id_t id, uint32_t *count, float *hand_back_m) {
    if (!sync_authority_body_const(&s->authority, id)) {
        *count = 0;
        *hand_back_m = 0.0f;
        return false;
    }
    const entry_t *e = &s->entries[body_sync_id_slot(id)];
    *count = e->lost_count;
    *hand_back_m = e->lost_hand_back;
    return e->lost_glide;
}

float body_sync_round_trip(const body_sync_t *s, uint8_t seat) { return sync_sender_round_trip(&s->sender, seat); }

bool body_sync_is_layer_copy(const body_sync_t *s, body_sync_id_t id) {
    const sync_authority_body_t *a = sync_authority_body_const(&s->authority, id);
    return a && !sync_authority_local(&s->authority, a) && s->entries[body_sync_id_slot(id)].copy_mode && s->entries[body_sync_id_slot(id)].layer;
}

uint32_t body_sync_old_owner_drops(const body_sync_t *s, body_sync_id_t id, uint8_t seat) {
    return s ? sync_authority_old_owner_drops(&s->authority, id, seat) : 0u;
}

bool body_sync_traffic(const body_sync_t *s, uint8_t seat, body_sync_traffic_t *out) {
    if (seat >= s->config.seats) {
        return false;
    }
    *out = s->traffic[seat];
    const sync_sender_stats_t *st = &s->sender.stats[seat];
    for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        out->sent_bytes[k] += st->bits[k] / 8u;
    }
    out->deferred = st->deferred;
    out->stale_max_ticks = st->stale_max_ticks;
    const sync_authority_t *a = &s->authority;
    if (sync_authority_is_host(a)) {
        out->takes = a->granted[seat];
        out->take_refusals = a->refused_takes[seat];
        out->reclaims = a->reclaimed[seat];
        out->take_ends = a->take_ends[seat];
        out->take_releases = a->take_releases[seat];
        out->take_reclaims = a->take_reclaims[seat];
        out->takes_held = 0;
        for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
            out->takes_held += a->bodies[slot].bound && a->bodies[slot].granted_take && a->bodies[slot].seat == seat ? 1u : 0u;
        }
    } else if (seat == BODY_SYNC_SEAT_HOST) {
        out->takes = a->takes_sent;
        out->returns = a->returns_sent;
        out->claim_timeouts = a->claims_expired;
        out->stale += a->holders_refused;
    }
    return true;
}

void body_sync_census(const body_sync_t *s, body_sync_census_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s) {
        return;
    }
    sync_authority_census(&s->authority, out);
    out->jumps = s->jumps;
    out->jump_sum_m = s->jump_sum_m;
    out->jump_max_m = s->jump_max_m;
}

void body_sync_stats(const body_sync_t *s, body_sync_stats_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s) {
        return;
    }
    out->seat = s->config.seat;
    for (uint8_t seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        /* A guest has one path, to the host. */
        bool path = seat != s->config.seat && (s->config.seat == BODY_SYNC_SEAT_HOST || seat == BODY_SYNC_SEAT_HOST);
        out->path[seat] = path && body_sync_traffic(s, seat, &out->traffic[seat]);
    }
    body_sync_census(s, &out->census);
}

const sync_authority_t *body_sync_core_authority(const body_sync_t *s) { return &s->authority; }
const body_sync_config_t *body_sync_core_config(const body_sync_t *s) { return &s->config; }
