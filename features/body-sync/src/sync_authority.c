#include <stdio.h>
#include <string.h>

#include "sync_authority.h"

static bool newer16(uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - b) > 0; }
static bool within16(uint16_t x, uint16_t from, uint16_t to) { return !newer16(from, x) && !newer16(x, to); }

static body_sync_result_t invalid(sync_authority_t *a, const char *what) {
    if (a->error && a->error_size) {
        snprintf(a->error, a->error_size, "%s", what);
    }
    return BODY_SYNC_INVALID;
}

static uint32_t slot_of(const sync_authority_t *a, const sync_authority_body_t *b) { return (uint32_t)(b - a->bodies); }

void sync_authority_init(sync_authority_t *a, uint8_t self, uint8_t seats, char *error, size_t error_size) {
    memset(a, 0, sizeof(*a));
    a->self = self;
    a->seats = seats;
    a->error = error;
    a->error_size = error_size;
}

bool sync_authority_is_host(const sync_authority_t *a) { return a->self == BODY_SYNC_SEAT_HOST; }

sync_authority_body_t *sync_authority_body(sync_authority_t *a, body_sync_id_t id) {
    uint32_t slot = body_sync_id_slot(id);
    if (slot >= BODY_SYNC_BODIES_MAX || body_sync_id_generation(id) == 0) {
        return NULL;
    }
    sync_authority_body_t *b = &a->bodies[slot];
    return b->bound && b->generation == body_sync_id_generation(id) ? b : NULL;
}

const sync_authority_body_t *sync_authority_body_const(const sync_authority_t *a, body_sync_id_t id) {
    return sync_authority_body((sync_authority_t *)a, id);
}

bool sync_authority_local(const sync_authority_t *a, const sync_authority_body_t *b) {
    return b->seat == a->self || (!sync_authority_is_host(a) && b->intent != SYNC_INTENT_NONE);
}

void sync_authority_census(const sync_authority_t *a, body_sync_census_t *out) {
    for (uint32_t k = 0; k < BODY_SYNC_BODIES_MAX; k++) {
        const sync_authority_body_t *b = &a->bodies[k];
        if (!b->bound) {
            continue;
        }
        out->bound++;
        out->local += sync_authority_local(a, b) ? 1u : 0u;
        if (b->seat < BODY_SYNC_SEATS_MAX) {
            out->owned[b->seat]++;
        }
    }
}

/* Its own words for a local body, or while nothing came; the newest received otherwise. */
static bool own_words(const sync_authority_t *a, const sync_authority_body_t *b) { return sync_authority_local(a, b) || !b->has_in; }

static body_sync_id_t named_holder(const sync_authority_t *a, const sync_authority_body_t *b) {
    return own_words(a, b) ? b->holder : b->in_holder;
}

void sync_authority_describe(const sync_authority_t *a, const sync_authority_body_t *b, body_sync_authority_t *out) {
    out->seat = b->seat;
    out->number = b->number;
    out->hold = (body_sync_hold_t)(own_words(a, b) ? b->hold : b->in_hold);
    out->holder = named_holder(a, b);
    out->base_kinematic = sync_authority_base(a, b);
}

bool sync_authority_base(const sync_authority_t *a, const sync_authority_body_t *b) {
    return sync_authority_local(a, b) ? b->base_kinematic : b->in_base_kinematic;
}

bool sync_authority_holder_ok(const sync_authority_t *a, body_sync_id_t id, body_sync_id_t holder) {
    for (uint32_t steps = 0; holder != BODY_SYNC_ID_NONE; steps++) {
        const sync_authority_body_t *h = sync_authority_body_const(a, holder);
        if (!h || holder == id || steps >= BODY_SYNC_BODIES_MAX) {
            return false;
        }
        holder = named_holder(a, h);
    }
    return true;
}

static body_sync_id_t id_of(const sync_authority_t *a, const sync_authority_body_t *b) { return body_sync_id_make(slot_of(a, b), b->generation); }

/* A carrier named while this side simulated the body was checked against its own holder, not
   against the copy's word, which names the body again as soon as it stops being local. When that
   word closes a loop it is refused and counted once: no later state names it again. */
static void leaving_local_revalidate(sync_authority_t *a, sync_authority_body_t *b) {
    if (b->has_in && !sync_authority_holder_ok(a, id_of(a, b), b->in_holder)) {
        b->in_holder = BODY_SYNC_ID_NONE;
        a->holders_refused++;
    }
}

/* Becoming local continues the last owner's body: its block now, its motion type and velocities
   at the next apply. The carrier stays only where asked (a seat that left); a claim or a move
   starts with no holder. */
static void take_local(sync_authority_body_t *b, bool keep_holder) {
    if (b->has_in) {
        b->flags = b->in_flags;
        b->hold = b->in_hold;
        b->data_size = b->in_data_size;
        memcpy(b->data, b->in_data, sizeof(b->data));
    }
    b->data_mine = false;
    b->holder = keep_holder && b->has_in ? b->in_holder : BODY_SYNC_ID_NONE;
    b->holder_mine = false;
    b->flags_mine = 0;
    b->locks_mine = false;
    b->base_kinematic = b->in_base_kinematic;
    b->base_mine = false;
    b->take_motion = false;
    b->resume = true;
}

/* Host: the one place the owner changes on the host; the epoch moves to `epoch`. */
static void host_move(sync_authority_t *a, sync_authority_body_t *b, uint8_t seat, uint16_t epoch, uint8_t hold, bool keep_holder) {
    bool was_local = sync_authority_local(a, b);
    uint32_t slot = slot_of(a, b);
    uint8_t from = b->seat;
    if (from != BODY_SYNC_SEAT_HOST) {
        a->ended[from][slot] = (sync_authority_ended_t){.valid = true, .from = b->granted, .to = b->number, .tick = a->now};
    }
    /* A body leaving the host goes on from the host's base until the new owner's states come. */
    if (was_local && seat != BODY_SYNC_SEAT_HOST) {
        b->in_base_kinematic = b->base_kinematic;
    }
    b->seat = seat;
    b->number = epoch;
    b->granted = epoch;
    b->notice = seat != BODY_SYNC_SEAT_HOST;
    if (seat == BODY_SYNC_SEAT_HOST && !was_local) {
        take_local(b, keep_holder);
    }
    if (seat != BODY_SYNC_SEAT_HOST) {
        b->holder = BODY_SYNC_ID_NONE;
    }
    /* What the host received was an older owner's: the new guest owner is read from the host's own
       move (this hold, no holder) until her states come. From a guest the flags and data stay the
       body's, as the new owner goes on from them. */
    if (seat != BODY_SYNC_SEAT_HOST && b->has_in) {
        if (from != BODY_SYNC_SEAT_HOST) {
            b->flags = b->in_flags;
            b->data_size = b->in_data_size;
            memcpy(b->data, b->in_data, sizeof(b->data));
        }
        b->has_in = false;
    }
    b->hold = hold;
}

/* Host: the epoch moves and the owner stays (a refusal, an assign to the owner's own seat). */
static void host_renumber(sync_authority_body_t *b, uint16_t epoch) {
    b->number = epoch;
    b->notice = b->seat != BODY_SYNC_SEAT_HOST;
}

static void drop_pending(sync_authority_t *a, uint8_t seat, uint32_t slot) {
    if (a->pending[seat][slot].active) {
        a->pending[seat][slot].active = false;
        a->pending_count--;
    }
}

static void forget_seat(sync_authority_t *a, uint8_t seat) {
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        drop_pending(a, seat, slot);
    }
}

void sync_authority_seat_joined(sync_authority_t *a, uint8_t seat) {
    if (!a->joined[seat]) {
        memset(a->ended[seat], 0, sizeof(a->ended[seat]));
    }
    forget_seat(a, seat);
    a->joined[seat] = true;
}

void sync_authority_seat_left(sync_authority_t *a, uint8_t seat) {
    a->joined[seat] = false;
    for (uint32_t slot = 0; sync_authority_is_host(a) && slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_authority_body_t *b = &a->bodies[slot];
        if (b->bound && b->seat == seat) {
            host_move(a, b, BODY_SYNC_SEAT_HOST, (uint16_t)(b->number + 1u), b->has_in ? b->in_hold : BODY_SYNC_HOLD_UNTIL_RELEASE, true);
        }
    }
    forget_seat(a, seat);
}

body_sync_result_t sync_authority_bind(sync_authority_t *a, body_sync_id_t id, uint8_t seat, uint16_t number) {
    uint32_t slot = body_sync_id_slot(id), generation = body_sync_id_generation(id);
    sync_authority_body_t *b = &a->bodies[slot];
    if (b->bound) {
        return BODY_SYNC_TAKEN;
    }
    uint32_t low = generation & 15u;
    if (sync_authority_is_host(a) && (a->unbound_ever[slot] & (1u << low)) && a->now - a->unbound_tick[slot][low] < a->rebind_ticks) {
        return BODY_SYNC_TAKEN;
    }
    memset(b, 0, sizeof(*b));
    for (uint8_t s = 0; s < BODY_SYNC_SEATS_MAX; s++) {
        a->ended[s][slot] = (sync_authority_ended_t){0};
    }
    b->bound = true;
    b->generation = (uint16_t)generation;
    b->seat = seat;
    b->number = number;
    b->granted = number;
    return BODY_SYNC_OK;
}

body_sync_result_t sync_authority_unbind(sync_authority_t *a, body_sync_id_t id, uint64_t freed[SYNC_AUTHORITY_SLOT_WORDS]) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (freed) {
        memset(freed, 0, SYNC_AUTHORITY_SLOT_WORDS * sizeof(freed[0]));
    }
    /* Nothing names a body that is gone: what it carried lets go, and the shell sets its motion. */
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_authority_body_t *o = &a->bodies[slot];
        if (!o->bound || o == b) {
            continue;
        }
        if (o->holder == id) {
            if (freed && sync_authority_local(a, o)) {
                freed[slot / 64] |= 1ull << (slot % 64);
            }
            o->holder = BODY_SYNC_ID_NONE;
        }
        o->in_holder = o->in_holder == id ? BODY_SYNC_ID_NONE : o->in_holder;
        o->last_holder = o->last_holder == id ? BODY_SYNC_ID_NONE : o->last_holder;
    }
    uint32_t slot = slot_of(a, b);
    b->bound = false;
    a->unbound_ever[slot] |= (uint16_t)(1u << (b->generation & 15u));
    a->unbound_tick[slot][b->generation & 15u] = a->now;
    for (uint8_t seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        a->ended[seat][slot] = (sync_authority_ended_t){0};
        drop_pending(a, seat, slot);
    }
    return BODY_SYNC_OK;
}

body_sync_result_t sync_authority_claim(sync_authority_t *a, body_sync_id_t id, body_sync_hold_t hold) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (hold > BODY_SYNC_HOLD_UNTIL_SETTLED) {
        return invalid(a, "claim: unknown hold");
    }
    if (sync_authority_is_host(a)) {
        if (b->seat != BODY_SYNC_SEAT_HOST) {
            host_move(a, b, BODY_SYNC_SEAT_HOST, (uint16_t)(b->number + 1u), (uint8_t)hold, false);
        }
        b->hold = (uint8_t)hold;
        return BODY_SYNC_OK;
    }
    if (!sync_authority_local(a, b)) {
        if (!a->joined[BODY_SYNC_SEAT_HOST]) {
            return invalid(a, "claim: no host");
        }
        b->intent = SYNC_INTENT_CLAIM;
        b->stamp = (uint16_t)(b->number + 1u);
        take_local(b, false);
    } else if (b->intent == SYNC_INTENT_RELEASE || b->intent == SYNC_INTENT_CANCEL) {
        /* Its release may have counted already: the claim takes the epoch after it. */
        b->intent = SYNC_INTENT_CLAIM;
        b->stamp++;
    }
    b->hold = (uint8_t)hold;
    return BODY_SYNC_OK;
}

body_sync_result_t sync_authority_release(sync_authority_t *a, body_sync_id_t id) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!sync_authority_local(a, b)) {
        return invalid(a, "release: the body is not simulated here");
    }
    if (!sync_authority_is_host(a) && b->intent != SYNC_INTENT_RELEASE && b->intent != SYNC_INTENT_CANCEL) {
        if (!a->joined[BODY_SYNC_SEAT_HOST]) {
            return invalid(a, "release: no host");
        }
        /* One past the newest epoch it sent: past its claim's while that waits. */
        bool confirmed = b->intent == SYNC_INTENT_NONE;
        b->stamp = (uint16_t)((confirmed ? b->number : b->stamp) + 1u);
        b->intent = confirmed ? (uint8_t)SYNC_INTENT_RELEASE : (uint8_t)SYNC_INTENT_CANCEL;
        if (confirmed) {
            b->in_base_kinematic = b->base_kinematic;
        }
        /* What it changed counted with the release, or never: a claim again starts clean. */
        b->flags_mine = 0;
        b->data_mine = false;
        b->holder_mine = false;
        b->locks_mine = false;
        b->base_mine = false;
    }
    b->hold = BODY_SYNC_HOLD_UNTIL_RELEASE;
    b->holder = BODY_SYNC_ID_NONE;
    return BODY_SYNC_OK;
}

bool sync_authority_poll(sync_authority_t *a, body_sync_claim_event_t *out) {
    if (!sync_authority_is_host(a) || a->pending_count == 0) {
        return false;
    }
    sync_authority_pending_t *best = NULL;
    uint8_t best_seat = 0;
    uint32_t best_slot = 0;
    for (uint8_t seat = 1; seat < a->seats; seat++) {
        for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
            sync_authority_pending_t *p = &a->pending[seat][slot];
            if (p->active && !p->polled && (!best || (int32_t)(p->order - best->order) < 0)) {
                best = p;
                best_seat = seat;
                best_slot = slot;
            }
        }
    }
    if (!best) {
        return false;
    }
    best->polled = true;
    *out = (body_sync_claim_event_t){.id = body_sync_id_make(best_slot, a->bodies[best_slot].generation),
                                     .seat = best_seat,
                                     .epoch = best->epoch,
                                     .tick = best->tick,
                                     .hold = (body_sync_hold_t)best->hold,
                                     .release = best->release};
    return true;
}

body_sync_result_t sync_authority_answer(sync_authority_t *a, const body_sync_claim_event_t *claim, bool granted, const sync_record_t **commit) {
    *commit = NULL;
    if (!sync_authority_is_host(a) || !claim) {
        return invalid(a, "answer: host only");
    }
    sync_authority_body_t *b = sync_authority_body(a, claim->id);
    if (!b || claim->seat == BODY_SYNC_SEAT_HOST || claim->seat >= a->seats) {
        return BODY_SYNC_UNKNOWN;
    }
    uint32_t slot = slot_of(a, b);
    sync_authority_pending_t *p = &a->pending[claim->seat][slot];
    if (!p->active || p->epoch != claim->epoch || p->release != claim->release) {
        return BODY_SYNC_UNKNOWN;
    }
    drop_pending(a, claim->seat, slot);
    /* Another move reached the claim's epoch first: the claimant hears that one. */
    if (!newer16(p->epoch, b->number)) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!granted) {
        host_renumber(b, p->epoch);
    } else if (p->release) {
        /* A claimant's: her pose ends it, the host keeps its own block and locks. */
        host_move(a, b, BODY_SYNC_SEAT_HOST, p->epoch, BODY_SYNC_HOLD_UNTIL_RELEASE, false);
        b->take_motion = true;
        b->take_locks = b->locks;
        sync_authority_block(a, b, &p->final.rare);
        *commit = &p->final;
    } else {
        host_move(a, b, claim->seat, p->epoch, p->hold, false);
    }
    return BODY_SYNC_OK;
}

body_sync_result_t sync_authority_assign(sync_authority_t *a, body_sync_id_t id, uint8_t seat, body_sync_hold_t hold) {
    if (!sync_authority_is_host(a)) {
        return invalid(a, "assign: host only");
    }
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (seat >= a->seats || (seat != BODY_SYNC_SEAT_HOST && !a->joined[seat]) || hold > BODY_SYNC_HOLD_UNTIL_SETTLED) {
        return invalid(a, "assign: nobody sits there, or an unknown hold");
    }
    uint16_t epoch = (uint16_t)(b->number + 1u);
    if (seat == b->seat && seat != BODY_SYNC_SEAT_HOST) {
        host_renumber(b, epoch); /* the owner goes on as she is: her word is newer than the host's */
        return BODY_SYNC_OK;
    }
    if (seat == b->seat) {
        b->number = epoch;
    } else {
        host_move(a, b, seat, epoch, (uint8_t)hold, false);
    }
    b->hold = (uint8_t)hold;
    b->holder = BODY_SYNC_ID_NONE;
    b->holder_mine = false;
    return BODY_SYNC_OK;
}

body_sync_result_t sync_authority_set_holder(sync_authority_t *a, body_sync_id_t id, body_sync_id_t holder) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!sync_authority_local(a, b) || !sync_authority_holder_ok(a, id, holder)) {
        return invalid(a, "set_holder: not local, or the holder is not a bound body other than this one that it does not hold");
    }
    b->holder = holder;
    b->holder_mine = true;
    if (holder != BODY_SYNC_ID_NONE) {
        b->last_holder = holder;
    }
    return BODY_SYNC_OK;
}

body_sync_result_t sync_authority_set_flags(sync_authority_t *a, body_sync_id_t id, uint8_t flags) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!sync_authority_local(a, b) || (flags >> BODY_SYNC_FLAG_BITS) != 0) {
        return invalid(a, "set_flags: not local, or bits above BODY_SYNC_FLAG_BITS");
    }
    b->flags_mine |= (uint8_t)(b->flags ^ flags);
    b->flags = flags;
    return BODY_SYNC_OK;
}

uint8_t sync_authority_flags(const sync_authority_t *a, body_sync_id_t id) {
    const sync_authority_body_t *b = sync_authority_body_const(a, id);
    return !b ? 0u : own_words(a, b) ? b->flags : b->in_flags;
}

body_sync_result_t sync_authority_set_data(sync_authority_t *a, body_sync_id_t id, const void *data, uint32_t size) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!sync_authority_local(a, b) || size > BODY_SYNC_DATA_MAX || (size && !data)) {
        return invalid(a, "set_data: not local, or more than BODY_SYNC_DATA_MAX bytes");
    }
    b->data_size = (uint8_t)size;
    memset(b->data, 0, sizeof(b->data));
    if (size) {
        memcpy(b->data, data, size);
    }
    b->data_mine = true;
    return BODY_SYNC_OK;
}

uint32_t sync_authority_data(const sync_authority_t *a, body_sync_id_t id, void *out, uint32_t capacity) {
    const sync_authority_body_t *b = sync_authority_body_const(a, id);
    if (!b || !out) {
        return 0;
    }
    bool mine = own_words(a, b);
    uint32_t size = mine ? b->data_size : b->in_data_size;
    size = size < capacity ? size : capacity;
    memcpy(out, mine ? b->data : b->in_data, size);
    return size;
}

void sync_authority_block(const sync_authority_t *a, const sync_authority_body_t *b, sync_rare_t *out) {
    bool mine = own_words(a, b);
    body_sync_id_t holder = named_holder(a, b);
    memset(out, 0, sizeof(*out));
    out->kinematic = b->kinematic;
    out->base_kinematic = sync_authority_base(a, b);
    out->locks = b->locks;
    out->flags = mine ? b->flags : b->in_flags;
    out->hold = mine ? b->hold : b->in_hold;
    out->holder_slot = holder == BODY_SYNC_ID_NONE ? (uint16_t)BODY_SYNC_BODIES_MAX : (uint16_t)body_sync_id_slot(holder);
    out->holder_generation_low = (uint8_t)(body_sync_id_generation(holder) & SYNC_GEN_MASK);
    out->has_data = true;
    out->data_size = mine ? b->data_size : b->in_data_size;
    memcpy(out->data, mine ? b->data : b->in_data, sizeof(out->data));
}

void sync_authority_received_data(sync_authority_body_t *b, uint8_t size, const uint8_t *data) {
    b->in_data_size = size > BODY_SYNC_DATA_MAX ? (uint8_t)BODY_SYNC_DATA_MAX : size;
    memcpy(b->in_data, data, sizeof(b->in_data));
}

bool sync_authority_received(sync_authority_t *a, sync_authority_body_t *b, uint8_t hold, body_sync_id_t holder, uint8_t flags) {
    bool read = sync_authority_holder_ok(a, id_of(a, b), holder);
    b->has_in = true;
    b->in_hold = hold;
    b->in_holder = read ? holder : BODY_SYNC_ID_NONE;
    b->in_flags = flags;
    return read;
}

void sync_authority_stamp(const sync_authority_t *a, const sync_authority_body_t *b, uint8_t *owner, uint16_t *epoch, uint8_t *intent) {
    bool waits = !sync_authority_is_host(a) && b->intent != SYNC_INTENT_NONE;
    *owner = waits ? a->self : b->seat;
    *epoch = waits ? b->stamp : b->number;
    *intent = waits ? b->intent : (uint8_t)SYNC_INTENT_NONE;
}

bool sync_authority_urgent(const sync_authority_t *a, const sync_authority_body_t *b) {
    return sync_authority_is_host(a) ? b->notice : b->intent != SYNC_INTENT_NONE;
}

static void yield(sync_authority_t *a, sync_authority_body_t *b, uint8_t owner, uint16_t epoch) {
    bool was_local = sync_authority_local(a, b);
    /* What this seat owned leaves it as this seat had it: the host holds no newer word of it. */
    if (was_local && b->seat == a->self) {
        b->in_base_kinematic = b->base_kinematic;
    }
    b->seat = owner;
    b->number = epoch;
    b->intent = SYNC_INTENT_NONE;
    if (was_local) {
        leaving_local_revalidate(a, b);
    }
}

sync_state_order_t sync_authority_guest_order(sync_authority_t *a, sync_authority_body_t *b, uint8_t owner, uint16_t epoch) {
    const uint8_t me = a->self;
    if (b->intent != SYNC_INTENT_NONE) {
        if (newer16(b->stamp, epoch)) {
            return SYNC_ORDER_LATE;
        }
        if (owner != me) {
            yield(a, b, owner, epoch);
            return SYNC_ORDER_COPY;
        }
        if (b->intent == SYNC_INTENT_RELEASE || b->intent == SYNC_INTENT_CANCEL) {
            /* The host's move for a release never names this seat: this is the ownership it ends,
               renumbered by a verdict on another seat's claim. The release goes again past it. */
            b->seat = me;
            b->number = epoch;
            b->stamp = (uint16_t)(epoch + 1u);
            return SYNC_ORDER_LOCAL;
        }
        b->seat = me;
        b->number = epoch;
        b->intent = SYNC_INTENT_NONE;
        return SYNC_ORDER_GRANTED;
    }
    if (b->seat == me) {
        if (!newer16(epoch, b->number)) {
            return owner == me && epoch == b->number ? SYNC_ORDER_LOCAL : SYNC_ORDER_LATE;
        }
        if (owner == me) {
            b->number = epoch; /* a verdict on another seat's claim, or an assign that leaves it here */
            return SYNC_ORDER_LOCAL;
        }
        yield(a, b, owner, epoch);
        return SYNC_ORDER_COPY;
    }
    if (owner == me) {
        if (!newer16(epoch, b->number)) {
            return SYNC_ORDER_LATE;
        }
        b->seat = me;
        b->number = epoch;
        return SYNC_ORDER_ASSIGNED;
    }
    if (newer16(b->number, epoch) || (epoch == b->number && owner != b->seat)) {
        return SYNC_ORDER_LATE;
    }
    b->seat = owner;
    b->number = epoch;
    return SYNC_ORDER_COPY;
}

void sync_authority_adopt(sync_authority_t *a, sync_authority_body_t *b, const sync_rare_t *block, body_sync_id_t holder, bool keep_own) {
    if (!keep_own) {
        take_local(b, false);
        b->hold = block->hold;
    }
    if (!(keep_own && b->holder_mine)) {
        bool read = sync_authority_holder_ok(a, id_of(a, b), holder);
        b->holder = read ? holder : BODY_SYNC_ID_NONE;
        a->holders_refused += read ? 0u : 1u;
    }
    if (!(keep_own && b->locks_mine)) {
        b->take_motion = true;
        b->take_locks = block->locks;
    }
    if (!(keep_own && b->base_mine)) {
        b->base_kinematic = block->base_kinematic;
    }
    uint8_t own = keep_own ? b->flags_mine : 0u;
    b->flags = (uint8_t)((block->flags & ~own) | (b->flags & own));
    if (block->has_data && !(keep_own && b->data_mine)) {
        b->data_size = block->data_size > BODY_SYNC_DATA_MAX ? (uint8_t)BODY_SYNC_DATA_MAX : block->data_size;
        memcpy(b->data, block->data, sizeof(b->data));
    }
    b->resume = true;
}

static void pend(sync_authority_t *a, uint8_t seat, uint32_t slot, uint32_t tick, const sync_record_t *r, bool release) {
    sync_authority_pending_t *p = &a->pending[seat][slot];
    if (p->active && p->release && release && r->epoch == p->epoch) {
        p->final = *r; /* the same release again: its newest state is the one to go on from */
        return;
    }
    bool fresh = !p->active || newer16(r->epoch, p->epoch) || (r->epoch == p->epoch && release && !p->release);
    if (!fresh) {
        return;
    }
    if (!p->active) {
        a->pending_count++;
    }
    *p = (sync_authority_pending_t){.active = true, .release = release, .epoch = r->epoch, .hold = r->rare.hold, .tick = tick, .order = a->order++};
    if (release) {
        p->final = *r;
    }
}

sync_intake_t sync_authority_intake(sync_authority_t *a, sync_authority_body_t *b, uint8_t seat, uint32_t tick, const sync_record_t *r) {
    if (!sync_authority_is_host(a) || seat == BODY_SYNC_SEAT_HOST || seat >= a->seats || r->owner != seat) {
        return SYNC_INTAKE_REJECT;
    }
    uint32_t slot = slot_of(a, b);
    bool owner = b->seat == seat;
    bool held = owner && within16(r->epoch, b->granted, b->number);
    switch (r->intent) {
    case SYNC_INTENT_NONE:
        if (!held) {
            return SYNC_INTAKE_REJECT;
        }
        b->notice = b->notice && r->epoch != b->number;
        return SYNC_INTAKE_STATE;
    case SYNC_INTENT_CLAIM:
        if (held) {
            return SYNC_INTAKE_POSE; /* granted, not yet heard: the claimant's block is not the body's */
        }
        if (!newer16(r->epoch, b->number)) {
            return SYNC_INTAKE_REJECT;
        }
        pend(a, seat, slot, tick, r, false);
        return SYNC_INTAKE_CLAIM;
    default: {
        bool confirmed = r->intent == SYNC_INTENT_RELEASE;
        if (owner && newer16(r->epoch, b->granted)) {
            drop_pending(a, seat, slot);
            host_move(a, b, BODY_SYNC_SEAT_HOST, newer16(r->epoch, b->number) ? r->epoch : (uint16_t)(b->number + 1u),
                      BODY_SYNC_HOLD_UNTIL_RELEASE, false);
            b->take_motion = true;
            /* A confirmed owner's block is the body's; a claimant's is not. */
            if (confirmed) {
                b->flags = r->rare.flags;
                b->base_kinematic = r->rare.base_kinematic;
                b->take_locks = r->rare.locks;
                if (r->rare.has_data) {
                    b->data_size = r->rare.data_size;
                    memcpy(b->data, r->rare.data, sizeof(b->data));
                }
            } else {
                b->take_locks = b->locks;
            }
            return SYNC_INTAKE_RELEASED;
        }
        /* Only a claimant lets go of what the host never gave her. */
        if (owner || confirmed || !newer16(r->epoch, b->number)) {
            return SYNC_INTAKE_REJECT;
        }
        pend(a, seat, slot, tick, r, true);
        return SYNC_INTAKE_CLAIM;
    }
    }
}

void sync_authority_received_motion(sync_authority_body_t *b, bool known, bool kinematic, uint8_t locks) {
    if (known) {
        b->kinematic = kinematic;
        b->locks = locks;
    }
}

void sync_authority_received_base(sync_authority_body_t *b, bool base_kinematic) { b->in_base_kinematic = base_kinematic; }

void sync_authority_note_motion(sync_authority_t *a, sync_authority_body_t *b, bool kinematic, uint8_t locks) {
    if (!sync_authority_local(a, b)) {
        return;
    }
    if (b->applied_valid) {
        b->locks_mine |= b->applied_locks != locks;
    }
    b->kinematic = kinematic;
    b->locks = locks;
}

bool sync_authority_resume_kinematic(const sync_authority_body_t *b) { return b->holder != BODY_SYNC_ID_NONE || b->base_kinematic; }

body_sync_result_t sync_authority_set_base_motion(sync_authority_t *a, body_sync_id_t id, bool kinematic) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    if (!b) {
        return BODY_SYNC_UNKNOWN;
    }
    if (!sync_authority_local(a, b)) {
        return invalid(a, "set_base_motion: not local");
    }
    b->base_kinematic = kinematic;
    b->base_mine = true;
    return BODY_SYNC_OK;
}

void sync_authority_bound_as(sync_authority_t *a, sync_authority_body_t *b, uint8_t hold, body_sync_id_t holder, uint8_t flags, bool base_kinematic) {
    (void)a;
    b->hold = hold;
    b->holder = holder;
    b->last_holder = holder;
    b->flags = flags;
    b->base_kinematic = base_kinematic;
    b->in_base_kinematic = base_kinematic;
}

uint8_t sync_authority_resume_locks(const sync_authority_body_t *b, bool received_known, uint8_t received_locks, uint8_t bound_locks) {
    return b->take_motion ? b->take_locks : received_known ? received_locks : bound_locks;
}

void sync_authority_applied(sync_authority_body_t *b, bool kinematic, uint8_t locks) {
    b->take_motion = false;
    b->applied_valid = true;
    b->applied_locks = locks;
    b->locks_mine = false;
    b->kinematic = kinematic;
    b->locks = locks;
}

uint8_t sync_authority_route(const sync_authority_t *a, uint32_t slot) {
    if (slot >= BODY_SYNC_BODIES_MAX || !a->bodies[slot].bound) {
        return 0;
    }
    const sync_authority_body_t *b = &a->bodies[slot];
    if (!sync_authority_is_host(a)) {
        return sync_authority_local(a, b) && a->joined[BODY_SYNC_SEAT_HOST] ? (uint8_t)(1u << BODY_SYNC_SEAT_HOST) : 0u;
    }
    uint8_t mask = 0;
    for (uint8_t seat = 1; seat < a->seats; seat++) {
        mask |= a->joined[seat] && (seat != b->seat || b->notice) ? (uint8_t)(1u << seat) : 0u;
    }
    return mask;
}

bool sync_authority_sends_sim(const sync_authority_t *a) { return !sync_authority_is_host(a); }

bool sync_authority_holds_dynamic(const sync_authority_t *a, const sync_authority_body_t *b, bool owner_kinematic) {
    return sync_authority_is_host(a) && !sync_authority_local(a, b) && b->seat != BODY_SYNC_SEAT_HOST && !owner_kinematic;
}

sync_hold_kind_t sync_authority_hold_kind(const sync_authority_t *a, const sync_authority_body_t *b, bool owner_kinematic) {
    return sync_authority_holds_dynamic(a, b, owner_kinematic) ? SYNC_HOLD_CORRECTED : SYNC_HOLD_DRIVEN;
}

bool sync_authority_settle(sync_authority_t *a, body_sync_id_t id, bool asleep, bool touched_moving, uint32_t age) {
    sync_authority_body_t *b = sync_authority_body(a, id);
    /* A guest's flight ends only once its claim is confirmed: a contact report of it waits for that
       epoch, and a release before would turn it into a cancellation with no epoch to report under. */
    if (!b || !sync_authority_local(a, b) || b->hold != BODY_SYNC_HOLD_UNTIL_SETTLED || b->intent == SYNC_INTENT_CLAIM) {
        return false;
    }
    sync_policy_flight_in_t in = {.asleep = asleep, .touched_body = touched_moving, .age = age};
    if (!sync_policy_flight_returns(&in)) {
        return false;
    }
    if (sync_authority_is_host(a)) {
        b->hold = BODY_SYNC_HOLD_UNTIL_RELEASE;
    } else {
        sync_authority_release(a, id);
    }
    return true;
}

body_sync_contact_verdict_t sync_authority_check_contact(const sync_authority_t *a, uint8_t seat, body_sync_id_t agent, uint16_t epoch,
                                                         uint32_t grace_ticks) {
    const sync_authority_body_t *b = sync_authority_body_const(a, agent);
    if (!b || !sync_authority_is_host(a) || seat == BODY_SYNC_SEAT_HOST || seat >= a->seats || !a->joined[seat]) {
        return BODY_SYNC_CONTACT_STALE;
    }
    if (b->seat == seat && within16(epoch, b->granted, b->number)) {
        return BODY_SYNC_CONTACT_OK;
    }
    /* A report of an ended ownership was sent before its owner heard of the end. Much later, it
       would credit a body somebody else moves. */
    const sync_authority_ended_t *e = &a->ended[seat][slot_of(a, b)];
    return e->valid && within16(epoch, e->from, e->to) && a->now - e->tick <= grace_ticks ? BODY_SYNC_CONTACT_OK : BODY_SYNC_CONTACT_STALE;
}

bool sync_authority_contact_epoch(const sync_authority_t *a, const sync_authority_body_t *b, uint16_t *epoch) {
    /* A claim's epoch is the host's to give: until a state names this side there is none. */
    if (!sync_authority_local(a, b) || b->seat != a->self || b->intent == SYNC_INTENT_CLAIM) {
        return false;
    }
    *epoch = b->number;
    return true;
}

body_sync_id_t sync_authority_holder_id(const sync_authority_t *a, uint32_t slot, uint8_t generation_low, uint8_t generation_bits) {
    if (slot >= BODY_SYNC_BODIES_MAX) {
        return BODY_SYNC_ID_NONE;
    }
    const sync_authority_body_t *h = &a->bodies[slot];
    uint32_t mask = (1u << generation_bits) - 1u;
    if (!h->bound || (h->generation & mask) != (generation_low & mask)) {
        return BODY_SYNC_ID_NONE;
    }
    return body_sync_id_make(slot, h->generation);
}
