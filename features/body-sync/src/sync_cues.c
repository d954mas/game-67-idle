#include "features/body_sync/body_sync_cues.h"

#include <string.h>

/* Signed distance from `newest` to `sequence` on the 16-bit circle, skipping 0: sequences never
   take 0, so the step from 65535 is 1. */
static int32_t distance(uint16_t newest, uint16_t sequence) {
    int32_t d = (int32_t)sequence - (int32_t)newest;
    if (d > 32767) {
        d -= 65535;
    } else if (d < -32767) {
        d += 65535;
    }
    return d;
}

/* Ticks run on a 32-bit circle: `tick` is before `than` within half of it. A plain compare would
   let one cue stamped near 2^32 stand as its origin's newest and refuse every later one. */
static bool before(uint32_t tick, uint32_t than) { return (int32_t)(tick - than) < 0; }

/* `tick` further than `far` from `picture` either way, the difference folded onto the circle as
   a signed 32-bit step: half the circle (-2^31) is far whichever way it is read. */
static bool far_from(uint32_t tick, uint32_t picture, uint32_t far) {
    int64_t d = (int32_t)(tick - picture);
    return d > (int64_t)far || d < -(int64_t)far;
}

bool body_sync_cues_init(body_sync_cues_t *cues, uint8_t seat, uint32_t seats, uint32_t tick_hz) {
    if (!cues || seats < 1 || seats > BODY_SYNC_SEATS_MAX || seat >= seats || tick_hz < 1 || tick_hz > 1000) {
        return false;
    }
    memset(cues, 0, sizeof(*cues));
    cues->seat = seat;
    cues->seats = (uint8_t)seats;
    cues->per_tick = BODY_SYNC_CUE_WINDOW / (tick_hz * BODY_SYNC_CUE_LAG_MAX_S);
    cues->far_ticks = BODY_SYNC_CUE_FAR_TICKS(tick_hz);
    return true;
}

bool body_sync_cues_make(body_sync_cues_t *cues, uint32_t tick, body_sync_cue_id_t *out) {
    if (!cues || !out) {
        return false;
    }
    body_sync_cue_origin_t *m = &cues->made;
    if (m->any && before(tick, m->tick)) {
        return false;
    }
    uint32_t count = m->any && tick == m->tick ? m->count : 0u;
    if (count >= cues->per_tick) {
        return false;
    }
    uint16_t next = (uint16_t)(m->sequence + 1u);
    *m = (body_sync_cue_origin_t){.any = true, .sequence = next == 0 ? 1 : next, .tick = tick, .count = count + 1u};
    *out = (body_sync_cue_id_t){.origin = cues->seat, .sequence = m->sequence};
    return true;
}

body_sync_cue_verdict_t body_sync_cues_take(body_sync_cues_t *cues, uint8_t from, body_sync_cue_id_t id, uint32_t tick, uint32_t now,
                                            body_sync_cue_picture_t picture) {
    if (!cues) {
        return BODY_SYNC_CUE_REFUSED;
    }
    bool host = cues->seat == BODY_SYNC_SEAT_HOST;
    if (id.origin >= cues->seats || id.sequence == 0 || from >= cues->seats || from == cues->seat) {
        return BODY_SYNC_CUE_REFUSED;
    }
    if (host ? from != id.origin : from != BODY_SYNC_SEAT_HOST) {
        return BODY_SYNC_CUE_REFUSED;
    }
    const int32_t window = BODY_SYNC_CUE_WINDOW;
    if (id.origin == cues->seat) {
        /* Played when made: what comes back is OWN, unless it names a cue never made here. */
        int32_t d = cues->made.any ? distance(cues->made.sequence, id.sequence) : 1;
        return d <= 0 && d > -window ? BODY_SYNC_CUE_OWN : BODY_SYNC_CUE_REFUSED;
    }
    body_sync_cue_origin_t *o = &cues->heard[id.origin];
    uint32_t count = 1;
    if (o->any) {
        int32_t d = distance(o->sequence, id.sequence);
        if (d <= 0) {
            return !host || d > -window ? BODY_SYNC_CUE_SEEN : BODY_SYNC_CUE_REFUSED;
        }
        if (host && d > window) {
            return BODY_SYNC_CUE_REFUSED;
        }
    }
    if (picture.known && far_from(tick, picture.tick, cues->far_ticks)) {
        return BODY_SYNC_CUE_FAR;
    }
    if (o->any) {
        /* A newest tick far from a known picture orders nothing: an honest one that old lies
           behind every tick the far rule lets through, and one far ahead was forged while no
           picture was known. */
        bool orders = !picture.known || !far_from(o->tick, picture.tick, cues->far_ticks);
        if (orders && before(tick, o->tick)) {
            return BODY_SYNC_CUE_REFUSED;
        }
        /* The cap counts in the host's own ticks: the guest stamps `tick` herself. */
        count = now == o->counted ? o->count + 1u : 1u;
    }
    o->any = true;
    o->sequence = id.sequence;
    o->tick = tick;
    o->count = count;
    o->counted = now;
    return host && count > cues->per_tick ? BODY_SYNC_CUE_CAPPED : BODY_SYNC_CUE_PLAY;
}

uint32_t body_sync_cues_relay_tick(body_sync_cues_t *cues, uint8_t origin, bool line_known, uint32_t line_tick, uint32_t now) {
    uint32_t tick = line_known ? line_tick : now;
    /* The line gives the earliest arrival, and this cue has arrived: a tick past `now` is a line
       not yet moved after a clock jump, or a forged stamp. */
    if (before(now, tick)) {
        tick = now;
    }
    if (!cues || origin >= cues->seats || origin == cues->seat) {
        return tick;
    }
    /* No honest line lies further back than the far bound, and a forged one taken as the order
       floor would make every later cue of its origin relay at it, far on every guest. */
    if (before(tick, now - cues->far_ticks)) {
        tick = now - cues->far_ticks;
    }
    body_sync_cue_origin_t *o = &cues->heard[origin];
    if (o->relayed_any && before(tick, o->relayed)) {
        tick = o->relayed;
    }
    o->relayed = tick;
    o->relayed_any = true;
    return tick;
}

bool body_sync_cues_due(body_sync_cue_picture_t picture, uint32_t tick) { return !picture.known || !before(picture.tick, tick); }

bool body_sync_cues_hold(body_sync_cues_t *cues, body_sync_cue_id_t id, uint32_t tick, uint32_t now, body_sync_cue_held_t *play) {
    body_sync_cue_held_t cue = {.id = id, .tick = tick, .since = now};
    if (!cues || id.origin >= cues->seats || id.origin == cues->seat) {
        *play = cue;
        return true;
    }
    body_sync_cue_held_t *held = cues->held[id.origin];
    uint8_t *count = &cues->held_count[id.origin];
    bool pushed = *count >= BODY_SYNC_CUE_HOLD_PER_ORIGIN;
    if (pushed) {
        *play = held[0];
        memmove(&held[0], &held[1], (size_t)(*count - 1u) * sizeof(held[0]));
        (*count)--;
    }
    held[(*count)++] = cue;
    return pushed;
}

bool body_sync_cues_release(body_sync_cues_t *cues, uint8_t origin, body_sync_cue_picture_t picture, uint32_t now, uint32_t wait,
                            body_sync_cue_held_t *out, bool *early) {
    if (!cues || origin >= BODY_SYNC_SEATS_MAX || cues->held_count[origin] == 0) {
        return false;
    }
    body_sync_cue_held_t *held = cues->held[origin];
    bool due = body_sync_cues_due(picture, held[0].tick);
    if (!due && now - held[0].since < wait) {
        return false;
    }
    *out = held[0];
    *early = !due;
    memmove(&held[0], &held[1], (size_t)(cues->held_count[origin] - 1u) * sizeof(held[0]));
    cues->held_count[origin]--;
    return true;
}

uint32_t body_sync_cues_held(const body_sync_cues_t *cues, uint8_t origin, const body_sync_cue_held_t **out) {
    if (!cues || origin >= BODY_SYNC_SEATS_MAX) {
        *out = NULL;
        return 0;
    }
    *out = cues->held[origin];
    return cues->held_count[origin];
}

void body_sync_cues_reset(body_sync_cues_t *cues, uint8_t seat) {
    if (cues && seat < BODY_SYNC_SEATS_MAX && seat != cues->seat) {
        cues->heard[seat] = (body_sync_cue_origin_t){0};
        cues->held_count[seat] = 0;
    }
}

const char *body_sync_cue_verdict_name(body_sync_cue_verdict_t verdict) {
    static const char *names[] = {"play", "own", "seen", "refused", "capped", "far"};
    return (uint32_t)verdict < sizeof(names) / sizeof(names[0]) ? names[verdict] : "unknown";
}
