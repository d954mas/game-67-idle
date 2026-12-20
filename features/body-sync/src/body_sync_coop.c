#include "features/body_sync/body_sync_coop.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/coop_net/coop_pace.h"
#include "sync_codec.h"
#include "sync_coop_wire.h"

enum {
    QUEUE_RECORDS_DEFAULT = 256,
    QUEUE_BYTES_DEFAULT = 65536,
    /* Entries a seat's queue keeps beyond the game's for the adapter's own records: a burst of
       spawns (a break) never waits on the game's queue. */
    SEAM_ENTRIES = 1024,
    /* Bytes beyond the game's for those entries, a wrap's gap included: a queue the game filled
       still takes the world's changes, and only a seat that stopped reading is closed. */
    SEAM_BYTES = (SEAM_ENTRIES + 2) * SYNC_COOP_SEAM_MAX,
    CLAIMS_MAX = 64,
    FATES_MAX = 64,
    WHY_MAX = 160,
};

typedef struct entry {
    uint32_t offset, size;
    uint8_t flags;
    bool seam;
} entry_t;

/* One seat's records in the order made: entries in a ring, their bytes in a ring of bytes from
   the first entry's offset to `tail`. A shed entry leaves its bytes as a hole until the head
   passes it. */
typedef struct out_queue {
    entry_t *entries;
    uint32_t entry_cap, head, count, game_count;
    uint8_t *bytes;
    uint32_t byte_cap, tail;
} out_queue_t;

typedef struct tracked_claim {
    body_sync_id_t id;
    body_sync_hold_t hold;
    bool retried;
    /* As the game had it the last apply it was local: what a claim once more gives back. */
    body_sync_id_t holder;
    bool kinematic;
} tracked_claim_t;

struct body_sync_coop {
    body_sync_coop_config_t config;
    coop_session_t *session;
    body_sync_t *seam;
    bool ready;
    bool closed;
    double now_s;
    coop_pace_t pace;
    bool paced;
    uint8_t *packet;
    uint32_t packet_cap;
    uint8_t *table; /* host: a joiner's baseline */
    out_queue_t queues[BODY_SYNC_SEATS_MAX];
    bool greet[BODY_SYNC_SEATS_MAX];
    body_sync_id_t characters[BODY_SYNC_SEATS_MAX];
    body_sync_coop_seat_stats_t stats[BODY_SYNC_SEATS_MAX];
    uint8_t left_pending; /* host: seats whose SEAT_LEFT the game saw; the seam hands them back next poll */
    bool close_pending;   /* guest: a CLOSED the next poll reports */
    uint32_t close_reason;
    tracked_claim_t claims[CLAIMS_MAX]; /* guest: claims not yet confirmed */
    uint32_t claim_count;
    body_sync_claim_event_t polled[CLAIMS_MAX]; /* host: claims the game polled and has not answered */
    uint32_t polled_count;
    /* host: the template of each slot's spawned body, by its id, for a joiner's baseline */
    body_sync_id_t spawned[BODY_SYNC_BODIES_MAX];
    uint8_t spawned_source[BODY_SYNC_BODIES_MAX];
    char why[WHY_MAX];
};

static void note(body_sync_coop_t *c, const char *text) { snprintf(c->why, sizeof(c->why), "%s", text); }

static uint64_t mix64(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

uint64_t body_sync_coop_config_key(const body_sync_config_t *seam) {
    return mix64(body_sync_config_key(seam) ^ (0xC0FE0000ull + SYNC_COOP_WIRE_VERSION));
}

// #region queue

static bool queue_init(out_queue_t *q, uint32_t records, uint32_t bytes) {
    q->entry_cap = records + SEAM_ENTRIES;
    q->byte_cap = bytes + SEAM_BYTES;
    q->entries = calloc(q->entry_cap, sizeof(*q->entries));
    q->bytes = malloc(q->byte_cap);
    return q->entries && q->bytes;
}

static void queue_free(out_queue_t *q) {
    free(q->entries);
    free(q->bytes);
}

static void queue_clear(out_queue_t *q) { q->head = q->count = q->game_count = q->tail = 0; }

static entry_t *queue_at(out_queue_t *q, uint32_t i) { return &q->entries[(q->head + i) % q->entry_cap]; }

/* Where `size` bytes go, or UINT32_MAX: contiguous, after the last record or wrapped to the start
   before the first, with the queue's bytes from its first record to these, gaps included, at
   most `limit`. */
static uint32_t queue_room(const out_queue_t *q, uint32_t size, uint32_t limit) {
    if (q->count == 0) {
        return size <= limit ? 0u : UINT32_MAX;
    }
    const uint32_t first = q->entries[q->head].offset;
    uint32_t at = UINT32_MAX;
    if (q->tail >= first) {
        at = size <= q->byte_cap - q->tail ? q->tail : size < first ? 0u : UINT32_MAX;
    } else if (size < first - q->tail) {
        at = q->tail;
    }
    if (at == UINT32_MAX) {
        return at;
    }
    const uint32_t span = at >= first ? at + size - first : q->byte_cap - first + at + size;
    return span <= limit ? at : UINT32_MAX;
}

static void queue_remove(out_queue_t *q, uint32_t i) {
    if (!queue_at(q, i)->seam) {
        q->game_count--;
    }
    for (uint32_t k = i; k + 1u < q->count; k++) {
        *queue_at(q, k) = *queue_at(q, k + 1u);
    }
    q->count--;
    if (q->count == 0) {
        q->tail = 0;
    }
}

static bool queue_push(out_queue_t *q, const uint8_t *bytes, uint32_t size, uint8_t flags, bool seam) {
    const uint32_t at = queue_room(q, size, q->byte_cap);
    if (at == UINT32_MAX || q->count >= q->entry_cap) {
        return false;
    }
    memcpy(q->bytes + at, bytes, size);
    *queue_at(q, q->count) = (entry_t){.offset = at, .size = size, .flags = flags, .seam = seam};
    q->count++;
    q->tail = at + size;
    q->game_count += seam ? 0u : 1u;
    return true;
}

static void queue_pop(out_queue_t *q) {
    if (!q->entries[q->head].seam) {
        q->game_count--;
    }
    q->head = (q->head + 1u) % q->entry_cap;
    q->count--;
    if (q->count == 0) {
        q->tail = 0;
    }
}

// #endregion

// #region create

static uint8_t spawn_source(void *context, body_sync_id_t id) {
    const body_sync_coop_t *c = context;
    const uint32_t slot = body_sync_id_slot(id);
    return slot < BODY_SYNC_BODIES_MAX && c->spawned[slot] == id ? c->spawned_source[slot] : (uint8_t)BODY_SYNC_TABLE_SCENE;
}

static bool make_seam(body_sync_coop_t *c, uint8_t seat, uint32_t seats) {
    body_sync_config_t sc = c->config.seam;
    sc.seat = seat;
    sc.seats = seats;
    c->seam = body_sync_create(&sc);
    if (!c->seam) {
        note(c, "the seam refused its config");
    }
    return c->seam != NULL;
}

body_sync_coop_t *body_sync_coop_create(const body_sync_coop_config_t *config, char *why, size_t why_size) {
    const char *error = NULL;
    if (!config || !config->link) {
        error = "no config or no link";
    } else if (config->host && (config->seats < 1 || config->seats > BODY_SYNC_SEATS_MAX)) {
        error = "seats out of range";
    } else if (!config->host && (!config->world.spawn || !config->world.remove || !config->world.bind || !config->world.scene_id)) {
        error = "a guest needs the world callbacks";
    }
    body_sync_coop_t *c = error ? NULL : calloc(1, sizeof(*c));
    if (!error && !c) {
        error = "out of memory";
    }
    if (error) {
        if (why && why_size > 0) {
            snprintf(why, why_size, "%s", error);
        }
        return NULL;
    }
    c->config = *config;
    const uint32_t records = config->record_queue_max ? config->record_queue_max : QUEUE_RECORDS_DEFAULT;
    uint32_t bytes = config->record_queue_bytes ? config->record_queue_bytes : QUEUE_BYTES_DEFAULT;
    bytes = bytes < 2u * COOP_RELIABLE_CAP ? 2u * COOP_RELIABLE_CAP : bytes;
    c->config.record_queue_max = records;
    c->config.record_queue_bytes = bytes;
    coop_session_config_t sc = {
        .link = config->link,
        .seats = config->seats,
        .build_key = config->build_key ^ body_sync_coop_config_key(&config->seam),
        .player_key = config->player_key,
        .world_key = config->world_key,
        .world_key_size = config->world_key_size,
        .baseline_max = BODY_SYNC_TABLE_MAX,
        .record_hold_max = 1u << 20,
        .tick_hz = config->seam.tick_hz,
        .tick = config->tick,
        .keep_seats = config->keep_seats,
        .silence_timeout_s = config->silence_timeout_s,
    };
    bool ok = true;
    for (uint32_t s = 0; s < BODY_SYNC_SEATS_MAX && ok; s++) {
        ok = queue_init(&c->queues[s], records, bytes);
    }
    const char *refused = coop_session_config_error(&sc, config->host);
    if (!ok || refused) {
        note(c, refused ? refused : "out of memory");
    } else if (config->host && !(c->table = malloc(BODY_SYNC_TABLE_MAX))) {
        note(c, "out of memory");
    } else if (config->host && !make_seam(c, BODY_SYNC_SEAT_HOST, config->seats)) {
        /* noted */
    } else if (!(c->session = config->host ? coop_session_host(&sc) : coop_session_join(&sc))) {
        note(c, "the session did not start");
    } else if (!(c->packet = malloc(c->packet_cap = coop_session_state_max(c->session)))) {
        note(c, "out of memory");
    } else {
        c->ready = config->host;
        /* Always: a zero fake clears what an earlier session on this link set. */
        (void)net_link_set_fake(config->link, &config->fake);
        return c;
    }
    if (why && why_size > 0) {
        snprintf(why, why_size, "%s", c->why);
    }
    body_sync_coop_destroy(c);
    return NULL;
}

void body_sync_coop_destroy(body_sync_coop_t *c) {
    if (!c) {
        return;
    }
    coop_session_destroy(c->session);
    body_sync_destroy(c->seam);
    for (uint32_t s = 0; s < BODY_SYNC_SEATS_MAX; s++) {
        queue_free(&c->queues[s]);
    }
    free(c->packet);
    free(c->table);
    free(c);
}

void body_sync_coop_leave(body_sync_coop_t *c) {
    if (c && c->session) {
        coop_session_destroy(c->session);
        c->session = NULL;
        c->ready = false;
        c->closed = true;
    }
}

body_sync_t *body_sync_coop_seam(const body_sync_coop_t *c) { return c ? c->seam : NULL; }
coop_session_t *body_sync_coop_session(const body_sync_coop_t *c) { return c ? c->session : NULL; }
uint32_t body_sync_coop_tick(const body_sync_coop_t *c) { return c && c->session ? coop_session_tick(c->session) : 0u; }
bool body_sync_coop_ready(const body_sync_coop_t *c) { return c && c->ready && c->seam && c->session && !c->closed; }
const char *body_sync_coop_last_error(const body_sync_coop_t *c) { return c ? c->why : ""; }

uint32_t body_sync_coop_record_max(const body_sync_coop_t *c) {
    uint32_t max = c && c->session ? coop_session_record_max(c->session) : 0u;
    return max > 0 ? max - 1u : 0u;
}

bool body_sync_coop_stats(const body_sync_coop_t *c, uint8_t seat, body_sync_coop_seat_stats_t *out) {
    if (!c || !out || seat >= BODY_SYNC_SEATS_MAX) {
        return false;
    }
    *out = c->stats[seat];
    out->records_queued = c->queues[seat].count;
    return true;
}

void body_sync_coop_session_stats(const body_sync_coop_t *c, coop_session_stats_t *out) {
    if (!c || !out || !c->session) {
        return;
    }
    coop_session_stats(c->session, out);
    if (c->paced) {
        coop_pace_annotate(&c->pace, out);
    }
}

// #endregion

// #region records out

static bool seat_open(const body_sync_coop_t *c, uint8_t seat) {
    if (!c->session || c->closed || seat >= BODY_SYNC_SEATS_MAX) {
        return false;
    }
    if (c->config.host) {
        return seat != BODY_SYNC_SEAT_HOST && coop_session_seated(c->session, seat);
    }
    return seat == BODY_SYNC_SEAT_HOST && c->ready;
}

/* A seat the queue cannot take the adapter's own record for is closed: it would hold a world the
   host no longer has. Only a guest that stopped reading fills it. */
static void seam_to(body_sync_coop_t *c, uint8_t seat, const uint8_t *bytes, uint32_t size) {
    if (!queue_push(&c->queues[seat], bytes, size, 0, true)) {
        coop_session_kick(c->session, seat, COOP_CLOSE_STALLED);
        queue_clear(&c->queues[seat]);
    }
}

/* Every seated guest that already holds the world; one still to be greeted gets it in its
   baseline. */
static void seam_to_all(body_sync_coop_t *c, const uint8_t *bytes, uint32_t size) {
    for (uint8_t seat = 1; seat < BODY_SYNC_SEATS_MAX; seat++) {
        if (seat_open(c, seat) && !c->greet[seat]) {
            seam_to(c, seat, bytes, size);
        }
    }
}

body_sync_coop_send_result_t body_sync_coop_send_record(body_sync_coop_t *c, uint8_t seat, const void *data, uint32_t size, uint32_t flags) {
    if (!c || !seat_open(c, seat)) {
        return BODY_SYNC_COOP_NO_SEAT;
    }
    if (!data || size == 0 || size > body_sync_coop_record_max(c)) {
        return BODY_SYNC_COOP_TOO_LARGE;
    }
    out_queue_t *q = &c->queues[seat];
    const bool sheddable = (flags & BODY_SYNC_COOP_SHEDDABLE) != 0;
    body_sync_coop_send_result_t result = BODY_SYNC_COOP_QUEUED;
    const uint32_t whole = size + 1u;
    const uint32_t limit = c->config.record_queue_bytes;
    if (q->game_count >= c->config.record_queue_max || queue_room(q, whole, limit) == UINT32_MAX) {
        if (sheddable) {
            c->stats[seat].records_shed++;
            return BODY_SYNC_COOP_SHED;
        }
        uint32_t i = 0;
        while (i < q->count && (queue_at(q, i)->seam || !(queue_at(q, i)->flags & BODY_SYNC_COOP_SHEDDABLE))) {
            i++;
        }
        if (i == q->count) {
            c->stats[seat].records_full++;
            return BODY_SYNC_COOP_FULL;
        }
        queue_remove(q, i);
        c->stats[seat].records_shed++;
        result = BODY_SYNC_COOP_QUEUED_SHED;
    }
    /* The family byte before the game's: one copy into the ring, contiguous. */
    const uint32_t at = queue_room(q, whole, limit);
    if (at == UINT32_MAX || q->count >= q->entry_cap) {
        c->stats[seat].records_full++;
        return BODY_SYNC_COOP_FULL;
    }
    q->bytes[at] = SYNC_COOP_FAMILY_GAME;
    memcpy(q->bytes + at + 1u, data, size);
    *queue_at(q, q->count) = (entry_t){.offset = at, .size = whole, .flags = (uint8_t)flags};
    q->count++;
    q->game_count++;
    q->tail = at + whole;
    return result;
}

// #endregion

// #region host's world changes

body_sync_result_t body_sync_coop_spawn(body_sync_coop_t *c, body_sync_id_t id, const body_sync_bind_t *bind, uint8_t source) {
    if (!c || !c->config.host || !bind || source == BODY_SYNC_TABLE_SCENE) {
        return BODY_SYNC_INVALID;
    }
    body_sync_result_t r = body_sync_bind(c->seam, id, bind);
    if (r != BODY_SYNC_OK) {
        return r;
    }
    c->spawned[body_sync_id_slot(id)] = id;
    c->spawned_source[body_sync_id_slot(id)] = source;
    b3WorldTransform t = b3Body_GetTransform(bind->body);
    b3Vec3 v = b3Body_GetLinearVelocity(bind->body), w = b3Body_GetAngularVelocity(bind->body);
    body_sync_authority_t a;
    body_sync_authority(c->seam, id, &a);
    body_sync_table_entry_t e = {
        .id = id,
        .seat = a.seat,
        .number = a.number,
        .hold = a.hold,
        .flags = body_sync_flags(c->seam, id),
        .base_kinematic = a.base_kinematic,
        .source = source,
        .position = {t.p.x, t.p.y, t.p.z},
        .rotation = {t.q.v.x, t.q.v.y, t.q.v.z, t.q.s},
        .velocity = {v.x, v.y, v.z},
        .angular = {w.x, w.y, w.z},
    };
    const body_sync_config_t *sc = &c->config.seam;
    sync_limits_t limits = {.max_speed = sc->max_speed, .max_spin = sc->max_spin};
    memcpy(limits.bounds_min, sc->bounds_min, sizeof(limits.bounds_min));
    memcpy(limits.bounds_max, sc->bounds_max, sizeof(limits.bounds_max));
    const float length = sqrtf(e.rotation[0] * e.rotation[0] + e.rotation[1] * e.rotation[1] + e.rotation[2] * e.rotation[2] + e.rotation[3] * e.rotation[3]);
    if (!sync_limit_motion(&limits, e.position, e.rotation, e.velocity, e.angular) || !(length > 0.5f && length < 2.0f)) {
        /* Not a number: the guests learn it from its states once it has a pose again. */
        note(c, "a spawn whose pose is not a number");
        return BODY_SYNC_OK;
    }
    for (int k = 0; k < 4; k++) {
        e.rotation[k] /= length;
    }
    uint8_t bytes[SYNC_COOP_SEAM_MAX];
    uint32_t size = sync_coop_write_spawn(&e, bytes, sizeof(bytes));
    seam_to_all(c, bytes, size);
    return BODY_SYNC_OK;
}

body_sync_result_t body_sync_coop_unbind(body_sync_coop_t *c, body_sync_id_t id) {
    if (!c || !c->config.host) {
        return BODY_SYNC_INVALID;
    }
    body_sync_result_t r = body_sync_unbind(c->seam, id);
    if (r == BODY_SYNC_OK) {
        if (c->spawned[body_sync_id_slot(id)] == id) {
            c->spawned[body_sync_id_slot(id)] = BODY_SYNC_ID_NONE;
        }
        uint8_t bytes[8];
        seam_to_all(c, bytes, sync_coop_write_unbind(id, bytes, sizeof(bytes)));
        for (uint32_t s = 0; s < BODY_SYNC_SEATS_MAX; s++) {
            c->characters[s] = c->characters[s] == id ? BODY_SYNC_ID_NONE : c->characters[s];
        }
    }
    return r;
}

body_sync_result_t body_sync_coop_bind_character(body_sync_coop_t *c, uint8_t seat, body_sync_id_t id) {
    if (!c || !c->config.host || seat >= c->config.seats) {
        return BODY_SYNC_INVALID;
    }
    body_sync_authority_t a;
    if (id != BODY_SYNC_ID_NONE) {
        if (!body_sync_authority(c->seam, id, &a)) {
            return BODY_SYNC_UNKNOWN;
        }
        if (a.seat != seat) {
            body_sync_result_t r = body_sync_assign(c->seam, id, seat, BODY_SYNC_HOLD_UNTIL_RELEASE);
            if (r != BODY_SYNC_OK) {
                return r;
            }
        }
    }
    c->characters[seat] = id;
    uint8_t bytes[8];
    seam_to_all(c, bytes, sync_coop_write_character(seat, id, bytes, sizeof(bytes)));
    return BODY_SYNC_OK;
}

body_sync_id_t body_sync_coop_character(const body_sync_coop_t *c, uint8_t seat) {
    return c && seat < BODY_SYNC_SEATS_MAX ? c->characters[seat] : BODY_SYNC_ID_NONE;
}

// #endregion

// #region claims

static tracked_claim_t *tracked(body_sync_coop_t *c, body_sync_id_t id) {
    for (uint32_t i = 0; i < c->claim_count; i++) {
        if (c->claims[i].id == id) {
            return &c->claims[i];
        }
    }
    return NULL;
}

static void untrack(body_sync_coop_t *c, tracked_claim_t *t) {
    *t = c->claims[--c->claim_count];
}

static bool confirmed(const body_sync_coop_t *c, body_sync_id_t id) {
    uint16_t epoch;
    return body_sync_is_local(c->seam, id) && body_sync_contact_epoch(c->seam, id, &epoch);
}

body_sync_result_t body_sync_coop_claim(body_sync_coop_t *c, body_sync_id_t id, body_sync_hold_t hold) {
    if (!c || !c->seam) {
        return BODY_SYNC_INVALID;
    }
    const bool was_confirmed = !c->config.host && confirmed(c, id);
    body_sync_result_t r = body_sync_claim(c->seam, id, hold);
    if (r != BODY_SYNC_OK || c->config.host || was_confirmed) {
        return r;
    }
    tracked_claim_t *t = tracked(c, id);
    if (t) {
        t->hold = hold;
    } else if (c->claim_count < CLAIMS_MAX) {
        c->claims[c->claim_count++] = (tracked_claim_t){.id = id, .hold = hold};
    }
    return r;
}

body_sync_result_t body_sync_coop_release(body_sync_coop_t *c, body_sync_id_t id) {
    if (!c || !c->seam) {
        return BODY_SYNC_INVALID;
    }
    tracked_claim_t *t = tracked(c, id);
    if (t) {
        untrack(c, t);
    }
    return body_sync_release(c->seam, id);
}

static void note_holds(body_sync_coop_t *c) {
    for (uint32_t i = 0; i < c->claim_count; i++) {
        tracked_claim_t *t = &c->claims[i];
        body_sync_authority_t a;
        const b3BodyId body = body_sync_body(c->seam, t->id);
        if (body_sync_is_local(c->seam, t->id) && body_sync_authority(c->seam, t->id, &a)) {
            t->holder = a.holder;
            t->kinematic = b3Body_GetType(body) == b3_kinematicBody;
        }
    }
}

/* The rule of body_sync_claim's contract: a caller still holding the grab claims once more. The
   game set the holder and the type after its own claim; the loss took both, so they come back
   here, or the hand would carry a free body nobody is named to hold. */
static void reclaim(body_sync_coop_t *c) {
    for (uint32_t i = 0; i < c->claim_count;) {
        tracked_claim_t *t = &c->claims[i];
        bool keep = false;
        if (b3Body_IsValid(body_sync_body(c->seam, t->id))) {
            if (body_sync_is_local(c->seam, t->id)) {
                keep = !confirmed(c, t->id);
            } else if (!t->retried && t->hold == BODY_SYNC_HOLD_UNTIL_RELEASE) {
                t->retried = true;
                keep = body_sync_claim(c->seam, t->id, t->hold) == BODY_SYNC_OK;
                if (keep && t->holder != BODY_SYNC_ID_NONE) {
                    (void)body_sync_set_holder(c->seam, t->id, t->holder);
                }
                if (keep && t->kinematic) {
                    b3Body_SetType(body_sync_body(c->seam, t->id), b3_kinematicBody);
                }
            }
        }
        if (keep) {
            i++;
        } else {
            untrack(c, t);
        }
    }
}

bool body_sync_coop_apply(body_sync_coop_t *c) {
    if (!body_sync_coop_ready(c)) {
        return false;
    }
    if (!c->config.host) {
        note_holds(c);
    }
    body_sync_apply(c->seam, coop_session_tick(c->session));
    if (!c->config.host) {
        reclaim(c);
    }
    return true;
}

/* The answer the game did not give: granted when the host owns the body and nobody holds it. */
static void answer_default(body_sync_coop_t *c, const body_sync_claim_event_t *claim) {
    body_sync_authority_t a;
    const bool grant = body_sync_authority(c->seam, claim->id, &a) && a.seat == BODY_SYNC_SEAT_HOST && a.holder == BODY_SYNC_ID_NONE;
    if (body_sync_answer(c->seam, claim, grant) == BODY_SYNC_OK && claim->seat < BODY_SYNC_SEATS_MAX) {
        c->stats[claim->seat].claims_defaulted++;
    }
}

bool body_sync_coop_poll_claim(body_sync_coop_t *c, body_sync_claim_event_t *out) {
    if (!c || !c->config.host || !out || !body_sync_poll_claim(c->seam, out)) {
        return false;
    }
    if (c->polled_count == CLAIMS_MAX) {
        /* The game holds more unanswered than a tick has: the oldest takes the default now. */
        answer_default(c, &c->polled[0]);
        memmove(c->polled, c->polled + 1, (CLAIMS_MAX - 1u) * sizeof(c->polled[0]));
        c->polled_count--;
    }
    c->polled[c->polled_count++] = *out;
    return true;
}

static void forget_polled(body_sync_coop_t *c, const body_sync_claim_event_t *claim) {
    for (uint32_t i = 0; i < c->polled_count; i++) {
        const body_sync_claim_event_t *p = &c->polled[i];
        if (p->id == claim->id && p->seat == claim->seat && p->epoch == claim->epoch) {
            memmove(&c->polled[i], &c->polled[i + 1u], (c->polled_count - i - 1u) * sizeof(c->polled[0]));
            c->polled_count--;
            return;
        }
    }
}

body_sync_result_t body_sync_coop_answer(body_sync_coop_t *c, const body_sync_claim_event_t *claim, bool granted) {
    if (!c || !c->config.host || !claim) {
        return BODY_SYNC_INVALID;
    }
    forget_polled(c, claim);
    return body_sync_answer(c->seam, claim, granted);
}

/* Every claim the game left: a polled claim is never polled again, so none waits past here. */
static void answer_waiting(body_sync_coop_t *c) {
    for (uint32_t i = 0; i < c->polled_count; i++) {
        answer_default(c, &c->polled[i]);
    }
    c->polled_count = 0;
    body_sync_claim_event_t claim;
    while (body_sync_poll_claim(c->seam, &claim)) {
        answer_default(c, &claim);
    }
}

// #endregion

// #region events in

void body_sync_coop_set_time(body_sync_coop_t *c, double now_s) {
    if (c && c->session) {
        c->now_s = now_s;
        coop_session_set_time(c->session, now_s);
    }
}

static void seat_reset(body_sync_coop_t *c, uint8_t seat) {
    if (seat >= BODY_SYNC_SEATS_MAX) {
        return;
    }
    queue_clear(&c->queues[seat]);
    c->greet[seat] = false;
    c->characters[seat] = BODY_SYNC_ID_NONE;
    c->stats[seat] = (body_sync_coop_seat_stats_t){0};
    for (uint32_t i = 0; i < c->polled_count;) {
        if (c->polled[i].seat == seat) {
            c->polled[i] = c->polled[--c->polled_count];
        } else {
            i++;
        }
    }
}

/* A guest's end: the session goes (the host reads LEFT) and the next poll reports `reason`. */
static void guest_close(body_sync_coop_t *c, uint32_t reason, const char *why) {
    if (why) {
        note(c, why);
    }
    coop_session_destroy(c->session);
    c->session = NULL;
    c->ready = false;
    c->closed = true;
    c->close_pending = true;
    c->close_reason = reason;
}

void body_sync_coop_refuse(body_sync_coop_t *c, uint8_t seat, uint32_t reason) {
    if (!c || !c->session || c->closed) {
        return;
    }
    if (c->config.host) {
        coop_session_kick(c->session, seat, reason);
    } else {
        guest_close(c, reason, NULL);
    }
}

static body_sync_table_limits_t world_limits(const body_sync_coop_t *c) {
    const body_sync_config_t *sc = &c->config.seam;
    body_sync_table_limits_t l = {
        .seats = coop_session_seats(c->session),
        .max_speed = sc->max_speed,
        .max_spin = sc->max_spin,
        .slots = c->config.world.slots,
        .spawn_base = c->config.world.spawn_base,
        .template_count = c->config.world.template_count,
        .context = c->config.world.context,
        .scene_id = c->config.world.scene_id,
    };
    memcpy(l.bounds_min, sc->bounds_min, sizeof(l.bounds_min));
    memcpy(l.bounds_max, sc->bounds_max, sizeof(l.bounds_max));
    return l;
}

/* A host's SEAM record on a guest; false when it does not parse. */
static bool seam_in(body_sync_coop_t *c, const uint8_t *data, uint32_t size, body_sync_coop_event_t *out) {
    const body_sync_table_limits_t limits = world_limits(c);
    sync_coop_seam_t r;
    if (!sync_coop_read_seam(data, size, &limits, &r, c->why, sizeof(c->why))) {
        return false;
    }
    const body_sync_table_world_t *w = &c->config.world;
    switch (r.kind) {
    case SYNC_COOP_SPAWN: {
        const body_sync_table_entry_t *e = &r.entry;
        if (b3Body_IsValid(body_sync_body(c->seam, e->id))) {
            note(c, "a spawn of a body bound already");
            return true;
        }
        b3BodyId body = w->spawn(w->context, e);
        body_sync_class_t body_class = BODY_SYNC_CLASS_LIGHT;
        if (!b3Body_IsValid(body) || !w->bind(w->context, e->id, &body, &body_class)) {
            note(c, "a spawn the world could not make");
            if (b3Body_IsValid(body)) {
                w->remove(w->context, e->id);
            }
            return true;
        }
        b3Body_SetType(body, e->base_kinematic ? b3_kinematicBody : b3_dynamicBody);
        body_sync_bind_t bind = {.body = body, .body_class = body_class, .authority = e->seat, .number = e->number, .hold = e->hold, .flags = e->flags};
        if (body_sync_bind(c->seam, e->id, &bind) != BODY_SYNC_OK) {
            note(c, "a spawn the seam would not bind");
            w->remove(w->context, e->id);
            return true;
        }
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_SPAWNED, .seat = BODY_SYNC_SEAT_HOST, .id = e->id};
        return true;
    }
    case SYNC_COOP_UNBIND: {
        const bool bound = b3Body_IsValid(body_sync_body(c->seam, r.id));
        body_sync_unbind(c->seam, r.id);
        if (bound) {
            w->remove(w->context, r.id);
        }
        for (uint32_t s = 0; s < BODY_SYNC_SEATS_MAX; s++) {
            c->characters[s] = c->characters[s] == r.id ? BODY_SYNC_ID_NONE : c->characters[s];
        }
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_UNBOUND, .seat = BODY_SYNC_SEAT_HOST, .id = r.id};
        return true;
    }
    case SYNC_COOP_CHARACTER:
        c->characters[r.seat] = r.id;
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_CHARACTER, .seat = r.seat, .id = r.id};
        return true;
    default:
        return false;
    }
}

/* What one session event is to the game: true with `out` filled when the game sees it. */
static bool route(body_sync_coop_t *c, const coop_event_t *ev, body_sync_coop_event_t *out) {
    const bool host = c->config.host;
    switch (ev->type) {
    case COOP_EVENT_WELCOME:
        if (coop_session_tick_hz(c->session) != c->config.seam.tick_hz) {
            guest_close(c, COOP_CLOSE_BUILD, "the host steps at another tick rate");
            return false;
        }
        if (!make_seam(c, coop_session_seat(c->session), coop_session_seats(c->session))) {
            guest_close(c, COOP_CLOSE_BUILD, NULL);
            return false;
        }
        body_sync_seat_joined(c->seam, BODY_SYNC_SEAT_HOST);
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_WELCOME, .seat = coop_session_seat(c->session), .tick = ev->tick,
                                        .data = ev->data, .size = ev->size};
        return true;
    case COOP_EVENT_SEAT_JOINED:
        if (host) {
            if (ev->seat >= BODY_SYNC_SEATS_MAX) {
                return false;
            }
            seat_reset(c, ev->seat);
            body_sync_seat_joined(c->seam, ev->seat);
            c->greet[ev->seat] = true;
            /* Who plays which character goes first behind the cut, before anything the game queues:
               a place per seat now, filled at the cut (greet) with the characters as they are then. */
            for (uint8_t s = 0; s < c->config.seats; s++) {
                uint8_t bytes[8];
                seam_to(c, ev->seat, bytes, sync_coop_write_character(s, BODY_SYNC_ID_NONE, bytes, sizeof(bytes)));
            }
        }
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_SEAT_JOINED, .seat = ev->seat, .identity = ev->identity, .player_key = ev->player_key};
        return true;
    case COOP_EVENT_SEAT_LEFT:
        if (host && ev->seat < BODY_SYNC_SEATS_MAX) {
            seat_reset(c, ev->seat);
            c->left_pending |= (uint8_t)(1u << ev->seat);
        } else if (!host && ev->seat < BODY_SYNC_SEATS_MAX) {
            c->characters[ev->seat] = BODY_SYNC_ID_NONE;
        }
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_SEAT_LEFT, .seat = ev->seat, .identity = ev->identity, .reason = ev->reason, .kept = ev->kept};
        return true;
    case COOP_EVENT_CLOSED:
        /* The session stays readable (its tick, its stats) until destroy. */
        c->ready = false;
        c->closed = true;
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_CLOSED, .reason = ev->reason};
        return true;
    case COOP_EVENT_STATE:
        if (body_sync_coop_ready(c) && body_sync_receive_state(c->seam, ev->seat, ev->tick, ev->data, ev->size) == BODY_SYNC_FORMAT) {
            note(c, body_sync_last_error(c->seam));
            body_sync_coop_refuse(c, ev->seat, COOP_CLOSE_FORMAT);
        }
        return false;
    case COOP_EVENT_RECORD:
        /* Before READY a record is inside the baseline: the session holds the later ones back. */
        if (!body_sync_coop_ready(c)) {
            return false;
        }
        if (ev->size >= 1u && ev->data[0] == SYNC_COOP_FAMILY_GAME) {
            *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_RECORD, .seat = ev->seat, .tick = ev->tick, .data = ev->data + 1, .size = ev->size - 1u};
            return true;
        }
        if (!host && ev->seat == BODY_SYNC_SEAT_HOST && ev->size >= 1u && ev->data[0] == SYNC_COOP_FAMILY_SEAM) {
            if (seam_in(c, ev->data, ev->size, out)) {
                return out->type != 0;
            }
        } else {
            note(c, "a record of no family this side takes");
        }
        body_sync_coop_refuse(c, ev->seat, COOP_CLOSE_FORMAT);
        return false;
    case COOP_EVENT_EXTRA:
        return false; /* The body adapter consumes only the session lanes. */
    case COOP_EVENT_JOIN_DROPPED:
        return false; /* A peer that never took a seat has no body. */
    case COOP_EVENT_BASELINE: {
        if (host || !c->seam || c->ready) {
            note(c, "a baseline this side did not wait for");
            body_sync_coop_refuse(c, BODY_SYNC_SEAT_HOST, COOP_CLOSE_FORMAT);
            return false;
        }
        if (!body_sync_table_apply(c->seam, ev->data, ev->size, &c->config.world, c->why, sizeof(c->why))) {
            guest_close(c, COOP_CLOSE_WORLD, NULL);
            return false;
        }
        c->ready = true;
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_READY, .seat = coop_session_seat(c->session), .tick = ev->tick};
        return true;
    }
    }
    return false;
}

bool body_sync_coop_poll(body_sync_coop_t *c, body_sync_coop_event_t *out) {
    if (!c || !out) {
        return false;
    }
    /* The game saw these seats leave while their bodies were still theirs; now the host takes them. */
    for (uint8_t seat = 0; c->left_pending && seat < BODY_SYNC_SEATS_MAX; seat++) {
        if (c->left_pending & (1u << seat)) {
            body_sync_seat_left(c->seam, seat);
            c->left_pending &= (uint8_t)~(1u << seat);
        }
    }
    while (!c->close_pending && c->session && !c->closed) {
        coop_event_t ev;
        if (!coop_session_poll(c->session, &ev)) {
            return false;
        }
        memset(out, 0, sizeof(*out));
        if (route(c, &ev, out)) {
            return true;
        }
    }
    if (c->close_pending) {
        c->close_pending = false;
        *out = (body_sync_coop_event_t){.type = BODY_SYNC_COOP_EVENT_CLOSED, .reason = c->close_reason};
        return true;
    }
    return false;
}

// #endregion

// #region end of tick

static void greet(body_sync_coop_t *c, uint8_t seat) {
    char why[WHY_MAX];
    uint32_t size = body_sync_table_write(c->seam, spawn_source, c, c->table, BODY_SYNC_TABLE_MAX, why, sizeof(why));
    if (size == 0) {
        note(c, why);
        coop_session_kick(c->session, seat, COOP_CLOSE_WORLD);
        c->greet[seat] = false;
        return;
    }
    if (coop_session_send_baseline(c->session, seat, c->table, size) != COOP_SEND_OK) {
        return; /* the cut found no room: the next tick tries again, the queue waits */
    }
    c->greet[seat] = false;
    /* The join's places, first in the queue: nothing else seam-made reaches a seat being greeted. */
    out_queue_t *q = &c->queues[seat];
    for (uint32_t s = c->config.seats < q->count ? c->config.seats : q->count; s-- > 0;) {
        const entry_t *e = queue_at(q, s);
        if (c->characters[s] == BODY_SYNC_ID_NONE) {
            queue_remove(q, s);
        } else {
            (void)sync_coop_write_character((uint8_t)s, c->characters[s], q->bytes + e->offset, e->size);
        }
    }
}

static void send_state(body_sync_coop_t *c, uint8_t seat, uint32_t tick, uint32_t *flushed) {
    const uint32_t cap = c->packet_cap;
    const bool due = !c->paced || coop_pace_due(&c->pace, seat, tick);
    /* Below full pace the budget is the tick's bytes to the seat, all packets together; the seam
       goes on from its cursor the next due tick, so every body takes its turn. */
    const uint32_t budget = c->paced ? coop_pace_budget(&c->pace, seat) : cap;
    const bool limited = budget < cap;
    const uint32_t floor = body_sync_state_budget_min(c->seam);
    uint32_t left = limited ? budget : UINT32_MAX;
    uint32_t size = 0;
    bool tried = false, sent = false;
    while (due && left >= floor && body_sync_write_state(c->seam, seat, c->packet, left < cap ? left : cap, &size)) {
        uint32_t number = 0;
        *flushed += size;
        left -= limited ? size : 0u;
        tried = true;
        if (coop_session_send_state(c->session, seat, c->packet, size, &number) == COOP_SEND_OK) {
            body_sync_state_sent(c->seam, seat, number);
            sent = true;
        }
    }
    c->stats[seat].state_ticks_due += tried ? 1u : 0u;
    c->stats[seat].state_ticks_sent += sent ? 1u : 0u;
    uint32_t numbers[FATES_MAX];
    const uint32_t n = body_sync_unresolved(c->seam, seat, numbers, FATES_MAX);
    for (uint32_t i = 0; i < n; i++) {
        const coop_packet_fate_t fate = coop_session_packet_fate(c->session, seat, numbers[i]);
        if (fate != COOP_PACKET_PENDING) {
            body_sync_resolve(c->seam, seat, numbers[i], fate == COOP_PACKET_ARRIVED);
        }
    }
}

static void send_records(body_sync_coop_t *c, uint8_t seat, uint32_t *flushed) {
    out_queue_t *q = &c->queues[seat];
    while (q->count > 0) {
        const entry_t *e = &q->entries[q->head];
        if (coop_session_send_record(c->session, seat, q->bytes + e->offset, e->size) != COOP_SEND_OK) {
            return; /* FULL holds this one and every later one to the next tick */
        }
        *flushed += e->size;
        if (c->config.record_sent) {
            c->config.record_sent(c->config.world.context, seat, e->seam, q->bytes + e->offset + 1u, e->size - 1u);
        }
        c->stats[seat].records_sent++;
        c->stats[seat].record_bytes_sent += e->size;
        queue_pop(q);
    }
}

void body_sync_coop_end_tick(body_sync_coop_t *c) {
    if (!c || !c->session || c->closed) {
        return;
    }
    if (c->config.host) {
        answer_waiting(c);
    }
    if (c->seam && !c->paced) {
        const uint32_t floor = body_sync_state_budget_min(c->seam);
        const coop_pace_config_t pc = {.tick_hz = c->config.seam.tick_hz, .budget_max = c->packet_cap, .budget_min = floor < c->packet_cap ? floor : c->packet_cap};
        c->paced = coop_pace_init(&c->pace, &pc);
    }
    if (c->paced) {
        coop_session_stats_t stats;
        coop_session_stats(c->session, &stats);
        coop_pace_update(&c->pace, &stats, c->now_s);
    }
    const uint32_t tick = coop_session_tick(c->session);
    for (uint8_t seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        if (!seat_open(c, seat)) {
            continue;
        }
        if (c->greet[seat]) {
            greet(c, seat);
        }
        uint32_t flushed = 0;
        send_state(c, seat, tick, &flushed);
        if (!c->greet[seat]) {
            send_records(c, seat, &flushed);
        }
        c->stats[seat].ticks_over_packet += flushed > c->packet_cap ? 1u : 0u;
    }
    coop_session_set_idle_ticks(c->session, c->paced ? coop_pace_idle_ticks(&c->pace) : 1u);
    coop_session_end_tick(c->session);
}

// #endregion
