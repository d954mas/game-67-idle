#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync.h"
#include "body_sync_core.h"
#include "sync_authority.h"
#include "sync_codec.h"
#include "sync_masks.h"
#include "sync_playback.h"
#include "sync_policy.h"
#include "sync_receiver.h"
#include "sync_sender.h"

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
    bool meets_characters; /* a LIGHT copy that keeps this side's character bits */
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
    /* A flight's velocity as last driven less its owner's as played then: the correction it
       carries while it coasts, which no contact of the host's and no take-back may keep. */
    float carried_fix[3];
    float press_err; /* the dynamic hold's error at the last apply, m */
    bool waited;        /* playback waited at its newest snapshot last tick... */
    uint32_t waited_at; /* ...this one, by its tick */
    uint32_t flight_ticks; /* collects in a row this side has flown it (a hold until settled) */
    /* A guest's claim goes on from the pose this side shows. */
    bool keep_own;
    uint16_t place_wait; /* ticks a placement has waited on a body this side simulates, from its first */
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
    /* A local body's pose its sleep is measured from: the last read awake, or the last move (body_rests). */
    bool sleep_anchored;
    float sleep_at[3], sleep_turn[4];
    /* A body a guest released at rest: her rest pose, which the host goes on from. */
    float rest_at[7];
    /* Host: the ownership number the newest state received of a guest's body was taken under. */
    uint16_t in_number;
    bool rest_set; /* set on its owner's rest pose since that rest began */
} entry_t;

struct body_sync {
    body_sync_config_t config;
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
    bool heard[BODY_SYNC_SEATS_MAX]; /* host: a state naming a body came from the seat since it joined */
    body_sync_traffic_t traffic[BODY_SYNC_SEATS_MAX];
    /* Placements of a shown copy: the census's jumps. */
    uint64_t jumps;
    double jump_sum_m;
    float jump_max_m;
    sync_body_input_t inputs[BODY_SYNC_BODIES_MAX];
    uint8_t send_to[BODY_SYNC_BODIES_MAX];
    sync_record_t scratch[BODY_SYNC_BODIES_MAX];
    char error[128];
    /* A bound body's slot by its Box3D index, to tell a contact with a body this side simulates:
       open addressing, BODY_SLOTS_HASH entries for at most BODY_SYNC_BODIES_MAX bodies. */
    int32_t hash_index[BODY_SLOTS_HASH];
    uint16_t hash_slot[BODY_SLOTS_HASH];
};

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

body_sync_t *body_sync_create(const body_sync_config_t *config) {
    if (!config || !b3World_IsValid(config->world) || config->seats < 1 || config->seats > BODY_SYNC_SEATS_MAX ||
        config->seat >= config->seats || config->tick_hz < 1 || config->tick_hz > 1000 || config->delay_min > 60 || config->delay_max > 60 ||
        config->authority != BODY_SYNC_AUTHORITY_HOST ||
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

void body_sync_destroy(body_sync_t *sync) {
    if (!sync) {
        return;
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        entry_t *e = &sync->entries[slot];
        if (sync->authority.bodies[slot].bound && b3Body_IsValid(e->body)) {
            sync_masks_restore(&e->masks, e->body);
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
    s->heard[seat] = false;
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
           !(s->config.character_category && sync_masks_shapes(bind->body) > BODY_SYNC_SHAPES_MAX) && bind->hold <= BODY_SYNC_HOLD_UNTIL_SETTLED &&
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
    uint32_t grace = (uint32_t)ceilf(ticks);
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
    /* A target the claimant's seat moves itself is judged where its own taken states put it at the
       contact, not where it went since. */
    const sync_authority_body_t *tb = sync_authority_body_const(&s->authority, target);
    const sync_authority_pose_t *then = tb ? sync_authority_pose_at(&s->authority, tb, seat, contact_tick, (uint32_t)ceilf(ticks)) : NULL;
    /* Otherwise it is the host's body as it is now, put back along its own velocity. */
    b3Vec3 v = b3Body_GetLinearVelocity(t->body);
    scene.target_velocity[0] = v.x;
    scene.target_velocity[1] = v.y;
    scene.target_velocity[2] = v.z;
    scene.rewind = !then;
    if (then) {
        const float *at = then->position;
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
    if (!is_host(s) || from == BODY_SYNC_SEAT_HOST || a->seat == BODY_SYNC_SEAT_HOST || a->seat == from) {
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
    /* A joiner drops the host's states until it holds the world, yet each arrived and counts as
       delivered. Its first state naming a body says it holds the world now: everything goes again. */
    if (is_host(s) && count > 0 && !s->heard[seat]) {
        s->heard[seat] = true;
        sync_sender_seat(&s->sender, seat, true);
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
   linear slop. Two pictures of a resting contact differ by the copy grid (SYNC_COPY_GRID_M,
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

/* Whether a placement of this copy on (p, q) waits: the pose lies inside a body this side
   simulates, where the copy would fling it. A copy never drawn has no pose to keep and is placed
   at once. A drawn one waits at most SYNC_PLACE_WAIT_TICKS from the first tick it waited, then is
   placed all the same: the count stays full until place() or a clear pose starts it over. */
static bool place_waits(body_sync_t *s, entry_t *e, const float p[3], const float q[4]) {
    if (!e->shown) {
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
    if (lands_inside(s, e->body, drawn, turned, true)) {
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
                       (play.past || play.frozen);
    a->released = false;
    bool was_simulated = b3Body_GetType(e->body) == b3_dynamicBody;
    e->rest_set = false;
    uint8_t locks = sync_authority_resume_locks(a, in->has && (in->known & SYNC_RARE_MOTION) != 0, in->rare.locks, locks_bits(e->bound_locks));
    bool kinematic = sync_authority_resume_kinematic(a);
    b3Body_SetType(e->body, kinematic ? b3_kinematicBody : b3_dynamicBody);
    if (!in->has && !was_copy && !a->take_motion) {
        sync_authority_applied(a, kinematic, locks_bits(b3Body_GetMotionLocks(e->body)));
        return;
    }
    b3Body_SetMotionLocks(e->body, locks_of(locks));
    sync_authority_applied(a, kinematic, locks);
    /* A body already local keeps the velocities it simulated (a throw made since the grant);
       only a copy taking over continues from the state received. */
    bool keep_own = e->keep_own;
    e->keep_own = false;
    /* The side taking a copy over from its own picture (a guest's claim) goes on from what it drew,
       its offset included: left in the offset, that glide would go on in a body it now simulates,
       and a grab would carry it off the hand. The other sides close their pictures by the law. */
    /* A body a guest released at rest goes on from her rest pose on the host: the host's picture
       glides to it by the law. */
    bool returned_resting = is_host(s) && in->has && in->newest.at_rest;
    if (keep_own && was_copy && !returned_resting) {
        bake_offset(s, e);
    }
    /* A copy this side simulated (driven dynamic) within the dead zone of a moving owner's last state
       keeps its pose, where its neighbours here let it lie, with the owner's velocities. A body
       released at rest goes on from her very rest pose. */
    bool keep_pose = false;
    keep_own = keep_own || (unheard_end && was_copy && was_simulated);
    /* Taken back from its copy, a flight goes on without the correction the copy carried: that
       is the copy catching up its owner, and the host's own simulation would carry it into what
       the flight strikes next. What it gained since as it coasted (falling, a knock) stays. */
    if (unheard_end && was_copy && was_simulated) {
        b3Vec3 v = b3Body_GetLinearVelocity(e->body);
        b3Body_SetLinearVelocity(e->body, (b3Vec3){v.x - e->carried_fix[0], v.y - e->carried_fix[1], v.z - e->carried_fix[2]});
    }
    memset(e->carried_fix, 0, sizeof(e->carried_fix));
    if (in->has && was_copy && was_simulated && !keep_own && !returned_resting) {
        float p[3], q[4], turn[3];
        pose_now(e->body, p, q);
        sync_turn_between(q, in->newest.rotation, turn);
        float dx = in->newest.position[0] - p[0], dy = in->newest.position[1] - p[1], dz = in->newest.position[2] - p[2];
        keep_pose = sqrtf(dx * dx + dy * dy + dz * dz) <= SYNC_COPY_DEAD_M && sqrtf(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2]) <= SYNC_COPY_DEAD_RAD;
    }
    /* Released at rest, the host goes on from her pose, unless that pose now lies inside a body this
       side simulates or static geometry: its word may have crossed a knock that moved the copy, and
       set back there the body would be flung. Then the copy is the truth it goes on from and her
       copy follows the host's. */
    if (returned_resting && was_copy && !keep_own) {
        memcpy(e->rest_at, in->newest.position, 3 * sizeof(float)); /* what within_rest_drift measures from */
        memcpy(e->rest_at + 3, in->newest.rotation, 4 * sizeof(float));
        float p[3], q[4];
        pose_now(e->body, p, q);
        if (within_rest_drift(e, p, q) || !lands_inside(s, e->body, in->newest.position, in->newest.rotation, true)) {
            place(s, e, in->newest.position, in->newest.rotation);
        }
        stop(e->body); /* her rest's velocities, nil */
        return;
    }
    if (in->has && was_copy && !keep_own) {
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
    if (speed > owner && meets_own_body(s, copy, speed * s->dt)) {
        for (int i = 0; i < 3; i++) {
            v[i] *= owner / speed;
        }
    }
}

/* A correction of a copy at rest: physics set on the pose, never driven there, so no velocity
   carries what lies on it. A remainder within the dead zone (the precision worlds at rest are held
   to), which the render offset would close whole at the next apply anyway (its least
   step, README "Playback"), is drawn where physics is at once, the same move a tick sooner; a
   larger one is placed, the offset gliding it. */
static void settle_at(body_sync_t *s, entry_t *e, const float p[3], const float q[4], const float position[3], const float rotation[4]) {
    float d[3] = {position[0] - p[0], position[1] - p[1], position[2] - p[2]};
    /* Drawn at once only with no glide under way: on one, the remainder joins the glide and its
       per-tick cap, so the drawn pose never moves more in a tick than the law allows. */
    if (sync_offset_is_none(&e->offset) && sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) <= SYNC_COPY_DEAD_M &&
        turn_of(q, rotation) <= SYNC_COPY_DEAD_RAD) {
        b3Body_SetTransform(e->body, (b3Vec3){position[0], position[1], position[2]}, quat_of(rotation));
        e->placed = true;
        e->shown = true;
        e->place_wait = 0;
        return;
    }
    place(s, e, position, rotation);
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
            if (!(along > 0.0f) || beside > SYNC_COPY_GRID_M * SYNC_COPY_GRID_M) {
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
   tolerance of her pose (SYNC_COPY_DEAD_M) and the hold's turn band of her facing, held off it by what it touches and not closing on it,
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
    if (!agent || !(v < SYNC_CORRECT_STILL_SPEED) || !(w < SYNC_CORRECT_STILL_SPIN) || !(now <= SYNC_COPY_DEAD_M) ||
        !(turn_of(q, play->rotation) <= SYNC_CORRECT_REST_RAD)) {
        return false;
    }
    bool closing = before > 0.0f && before - now >= 0.5f * before / SYNC_CORRECT_TICKS;
    return !closing && pressed_toward(e->body, err, now);
}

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
    float owner_speed = sqrtf(play.velocity[0] * play.velocity[0] + play.velocity[1] * play.velocity[1] + play.velocity[2] * play.velocity[2]);
    e->owner_speed = play.known ? owner_speed : 0.0f;
    uint8_t hold_in = a->has_in ? a->in_hold : a->hold;
    bool settling = hold_in == BODY_SYNC_HOLD_UNTIL_SETTLED;
    bool dynamic = sync_authority_hold_kind(&s->authority, a, copy_kinematic(s, slot)) == SYNC_HOLD_CORRECTED;
    /* A driven LIGHT copy lets this side's characters through, but a guest's throw the host holds
       dynamic keeps them: its flight strikes the host's character as it strikes the thrower's. */
    e->meets_characters = is_host(s) && e->body_class == BODY_SYNC_CLASS_LIGHT && a->seat != BODY_SYNC_SEAT_HOST && settling && dynamic;
    if (e->meets_characters) {
        sync_masks_restore(&e->masks, e->body);
    } else if (e->body_class == BODY_SYNC_CLASS_LIGHT && e->copy_mode) {
        sync_masks_clear(&e->masks, e->body, s->config.character_category);
    }
    /* A take that turns back into a copy while its claim still waited lost to the owner: what
       this side simulated since is the loser's picture, and the owner's is the playback pose. It
       is corrected at once; its placement glides as any other, up to SYNC_OFFSET_SNAP_M. */
    bool lost = !e->copy_mode && e->took && e->took_pending;
    if (lost) {
        float home_p[3], home_q[4], d[3];
        pose_now(e->body, home_p, home_q);
        for (int i = 0; i < 3; i++) {
            d[i] = play.known ? home_p[i] + e->offset.position[i] - play.position[i] : 0.0f;
        }
        e->lost_count++;
        e->lost_hand_back = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        e->lost_glide = true;
    }
    b3MotionLocks locks = dynamic && (in->known & SYNC_RARE_MOTION) ? locks_of(in->rare.locks) : (b3MotionLocks){0};
    if (!e->copy_mode || (b3Body_GetType(e->body) == b3_dynamicBody) != dynamic) {
        /* A copy starts with a placement at its playback pose; a body that was local has a
           drawn pose, so that placement goes to the render offset instead of jumping. */
        if (!e->copy_mode) {
            e->placed = false;
            e->took = false;
            if (e->body_class == BODY_SYNC_CLASS_LIGHT && !e->meets_characters) {
                sync_masks_clear(&e->masks, e->body, s->config.character_category);
            }
        }
        e->copy_mode = true;
        b3Body_SetType(e->body, dynamic ? b3_dynamicBody : b3_kinematicBody);
    }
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
    if (dynamic && settling && !play.at_rest && (stalled || play.past || play.frozen) && e->placed && !e->handover) {
        /* Coasting near a body this side simulates, it sheds the correction it carries, once:
           what is left is its owner's motion as last played, carried on as the owner's would be. */
        b3Vec3 now_v = b3Body_GetLinearVelocity(e->body);
        if (meets_own_body(s, e->body, b3Length(now_v) * s->dt)) {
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
    bool settled = e->rest_set && settled_near(e->body, p, q, play.position, play.rotation);
    bool rest_off = play.at_rest && !settled && !same_pose(p, q, play.position, play.rotation);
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
        if (!play.jumped && reachable && !handed && play.at_rest) {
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
        return;
    }
    if (play.at_rest) {
        stop(e->body);
        return;
    }
    if (dynamic) {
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
    } else if (play.frozen) {
        if (b3Body_IsAwake(e->body)) {
            stop(e->body);
        }
    } else {
        b3Body_SetTargetTransform(e->body, (b3WorldTransform){{play.position[0], play.position[1], play.position[2]}, quat_of(play.rotation)}, s->dt, true);
    }
}

/* A throw leaves its thrower's hand inside her reach: on another side her copy and the throw's play
   from different states, and one would strike the other. Each side keeps a throw (released in
   flight, SYNC_FLIGHT_SPEED or faster) off its last carrier until it has travelled her radius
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
        if (!b3Body_IsValid(her) || !(speed >= SYNC_FLIGHT_SPEED)) {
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
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_authority_body_t *a = &s->authority.bodies[slot];
        entry_t *e = &s->entries[slot];
        if (!a->bound || !b3Body_IsValid(e->body)) {
            continue;
        }
        sync_offset_decay(&e->offset, s->dt);
        /* The glide is over once what is left of the hand-back is inside the dead zone. */
        const float *o = e->offset.position;
        if (e->lost_glide && (sync_authority_local(&s->authority, a) || sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) < SYNC_COPY_DEAD_M)) {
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
        e->shown = true; /* drawn from its first apply on: later moves go to the offset */
    }
    release_filters(s);
}

/* A begin-touch of `body` with a body that is neither static nor `ignore`. */
static bool touched_moving(const b3ContactEvents *events, b3BodyId body, b3BodyId ignore) {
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
            return true;
        }
    }
    return false;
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

static bool within_rest_drift(const entry_t *e, const float p[3], const float q[4]) {
    return settled_near(e->body, p, q, e->rest_at, e->rest_at + 3);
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
    r->origin.number = r->rare.number;
    in->present = true;
    in->asleep = body_rests(s, e, r->position, r->rotation);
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

void body_sync_collect(body_sync_t *s, uint32_t tick) {
    s->now = tick;
    s->authority.now = tick;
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
            bool touched = touched_moving(&events, e->body, ignore);
            sync_authority_settle(&s->authority, body_sync_id_make(slot, a->generation), !b3Body_IsAwake(e->body), touched,
                                  e->flight_ticks);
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

bool body_sync_meets_characters(const body_sync_t *s, body_sync_id_t id) {
    return sync_authority_body_const(&s->authority, id) && s->entries[body_sync_id_slot(id)].meets_characters;
}

float body_sync_round_trip(const body_sync_t *s, uint8_t seat) { return sync_sender_round_trip(&s->sender, seat); }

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
    if (!sync_authority_is_host(a) && seat == BODY_SYNC_SEAT_HOST) {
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
