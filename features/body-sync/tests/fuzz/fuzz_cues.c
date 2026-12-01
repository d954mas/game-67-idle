/* Cue ids from a peer (body_sync_cues_take), mixed with this endpoint's own cues (cues_make),
   the host's relay ticks (cues_relay_tick), the hold (cues_hold, _release, _held) and seat
   resets. Input: three bytes (this seat, the seats, the tick rate), then steps of eight bytes: an
   operation, the sender (a release's wait), the origin, a sequence (2), a tick step, a step of
   the local tick and the receiver's picture of the origin (bit 5: a relay without a line). A
   shadow kept from body_sync_cues.h alone, with its own arithmetic, predicts every verdict (PLAY,
   OWN, SEEN, REFUSED, CAPPED, FAR), every id made or refused, every relayed tick (never after
   `now`, never before the origin's last) and every cue the hold hands back, in what order and
   whether early, with each origin's held cues after every step; the cap is its definition, W over
   the ticks of BODY_SYNC_CUE_LAG_MAX_S, and the far bound two legs of those ticks and the longest
   playback delay. A tick step can stamp a cue half the 32-bit circle away, and a picture lies on
   either edge of the far bound. */

#include "features/body_sync/body_sync_cues.h"
#include "fuzz_common.h"

enum { STEP = 8, W = BODY_SYNC_CUE_WINDOW };

typedef struct shadow {
    bool any;
    uint16_t sequence;
    uint32_t tick;
    uint32_t count;   /* made at `tick`, or taken in the receiver's `counted` */
    uint32_t counted;
} shadow_t;

/* Steps from `from` to `to` on the circle of 65535 sequences that skips 0, as an index 0..65534
   taken modulo its size, then read as -32767..32767. */
static int32_t ahead(uint16_t from, uint16_t to) {
    uint32_t d = ((uint32_t)to + 65535u - (uint32_t)from) % 65535u;
    return d > 32767u ? (int32_t)d - 65535 : (int32_t)d;
}

/* `a` is before `b` on the 32-bit tick circle: b - a is 1 to half the circle. */
static bool tick_before(uint32_t a, uint32_t b) { return b - a - 1u < 0x80000000u; }

/* The most cues one tick may hold: an origin's cues over BODY_SYNC_CUE_LAG_MAX_S stay within W. */
static uint32_t cap_of(uint32_t tick_hz) {
    uint32_t p = 0;
    while ((uint64_t)(p + 1u) * tick_hz * BODY_SYNC_CUE_LAG_MAX_S <= W) {
        p++;
    }
    return p;
}

/* Ticks an honest cue lies from its picture at most: two legs to the close limit, one delay. */
static uint32_t far_of(uint32_t tick_hz) { return tick_hz * BODY_SYNC_CUE_LAG_MAX_S * 2u + BODY_SYNC_CUE_DELAY_MAX_TICKS; }

/* `a` lies more than `bound` from `b` around the 32-bit circle, the shorter way. */
static bool apart(uint32_t a, uint32_t b, uint32_t bound) {
    uint32_t forward = a - b, back = b - a;
    return (forward < back ? forward : back) > bound;
}

enum { QUOTA = BODY_SYNC_CUE_HOLD_PER_ORIGIN };

/* One origin's held cues as a ring: `head` the oldest, `n` of them. */
typedef struct ring {
    body_sync_cue_held_t cue[QUOTA];
    uint32_t head, n;
} ring_t;

typedef struct model {
    uint8_t seat, seats;
    bool host;
    uint32_t cap, far;
    shadow_t made, heard[BODY_SYNC_SEATS_MAX];
    bool relay_any[BODY_SYNC_SEATS_MAX];
    uint32_t relay[BODY_SYNC_SEATS_MAX]; /* the latest tick relayed per origin */
    ring_t held[BODY_SYNC_SEATS_MAX];
} model_t;

/* No line: `now`. Past `now`: `now`. Then, for another seat inside the seats, never more than
   the far bound before `now` and never before the last relayed of that origin. */
static uint32_t predict_relay(model_t *m, uint8_t origin, bool known, uint32_t line, uint32_t now) {
    uint32_t t = known ? line : now;
    if (tick_before(now, t)) {
        t = now;
    }
    if (origin >= m->seats || origin == m->seat) {
        return t;
    }
    uint32_t floor_tick = now - m->far;
    if (tick_before(t, floor_tick)) {
        t = floor_tick;
    }
    if (m->relay_any[origin] && tick_before(t, m->relay[origin])) {
        t = m->relay[origin];
    }
    m->relay_any[origin] = true;
    m->relay[origin] = t;
    return t;
}

static bool predict_due(body_sync_cue_picture_t picture, uint32_t tick) { return !picture.known || !tick_before(picture.tick, tick); }

/* True with the cue to play now: the cue itself for an origin never held, else the origin's
   oldest when its ring is full. */
static bool predict_hold(model_t *m, body_sync_cue_held_t cue, body_sync_cue_held_t *play) {
    if (cue.id.origin >= m->seats || cue.id.origin == m->seat) {
        *play = cue;
        return true;
    }
    ring_t *r = &m->held[cue.id.origin];
    bool full = r->n == QUOTA;
    if (full) {
        *play = r->cue[r->head];
        r->head = (r->head + 1u) % QUOTA;
        r->n--;
    }
    r->cue[(r->head + r->n) % QUOTA] = cue;
    r->n++;
    return full;
}

static bool predict_release(model_t *m, uint8_t origin, body_sync_cue_picture_t picture, uint32_t now, uint32_t wait,
                            body_sync_cue_held_t *out, bool *early) {
    if (origin >= BODY_SYNC_SEATS_MAX || m->held[origin].n == 0) {
        return false;
    }
    ring_t *r = &m->held[origin];
    const body_sync_cue_held_t *oldest = &r->cue[r->head];
    bool due = predict_due(picture, oldest->tick);
    if (!due && now - oldest->since < wait) {
        return false;
    }
    *out = *oldest;
    *early = !due;
    r->head = (r->head + 1u) % QUOTA;
    r->n--;
    return true;
}

static bool same_cue(const body_sync_cue_held_t *a, const body_sync_cue_held_t *b) {
    return a->id.origin == b->id.origin && a->id.sequence == b->id.sequence && a->tick == b->tick && a->since == b->since;
}

/* Every origin's held cues, oldest first, as the shadow has them. */
static void check_held(const body_sync_cues_t *cues, const model_t *m) {
    for (uint8_t o = 0; o < BODY_SYNC_SEATS_MAX; o++) {
        const body_sync_cue_held_t *held = NULL;
        uint32_t n = body_sync_cues_held(cues, o, &held);
        FUZZ_CHECK(n == m->held[o].n);
        for (uint32_t i = 0; i < n; i++) {
            FUZZ_CHECK(same_cue(&held[i], &m->held[o].cue[(m->held[o].head + i) % QUOTA]));
        }
    }
}

static body_sync_cue_verdict_t predict_take(model_t *m, uint8_t from, body_sync_cue_id_t id, uint32_t tick, uint32_t now,
                                            body_sync_cue_picture_t picture) {
    if (id.origin >= m->seats || id.sequence == 0 || from >= m->seats || from == m->seat) {
        return BODY_SYNC_CUE_REFUSED;
    }
    if (m->host ? from != id.origin : from != BODY_SYNC_SEAT_HOST) {
        return BODY_SYNC_CUE_REFUSED;
    }
    if (id.origin == m->seat) {
        int32_t d = m->made.any ? ahead(m->made.sequence, id.sequence) : 1;
        return d <= 0 && d > -W ? BODY_SYNC_CUE_OWN : BODY_SYNC_CUE_REFUSED;
    }
    shadow_t *o = &m->heard[id.origin];
    uint32_t count = 1;
    if (o->any) {
        int32_t d = ahead(o->sequence, id.sequence);
        if (d <= 0) {
            return !m->host || d > -W ? BODY_SYNC_CUE_SEEN : BODY_SYNC_CUE_REFUSED;
        }
        if (m->host && d > W) {
            return BODY_SYNC_CUE_REFUSED;
        }
    }
    if (picture.known && apart(tick, picture.tick, m->far)) {
        return BODY_SYNC_CUE_FAR;
    }
    if (o->any) {
        bool anchor_far = picture.known && apart(o->tick, picture.tick, m->far);
        if (!anchor_far && tick_before(tick, o->tick)) {
            return BODY_SYNC_CUE_REFUSED;
        }
        count = o->counted == now ? o->count + 1u : 1u;
    }
    *o = (shadow_t){.any = true, .sequence = id.sequence, .tick = tick, .count = count, .counted = now};
    return m->host && count > m->cap ? BODY_SYNC_CUE_CAPPED : BODY_SYNC_CUE_PLAY;
}

/* The sequence made next at `tick`, 0 when make must refuse. */
static uint16_t predict_make(model_t *m, uint32_t tick) {
    if (m->made.any && tick_before(tick, m->made.tick)) {
        return 0;
    }
    uint32_t count = m->made.any && m->made.tick == tick ? m->made.count : 0u;
    if (count >= m->cap) {
        return 0;
    }
    uint16_t next = m->made.sequence == 65535u ? 1u : (uint16_t)(m->made.sequence + 1u); /* 0 before the first: 1 */
    m->made = (shadow_t){.any = true, .sequence = next, .tick = tick, .count = count + 1u};
    return next;
}

static void write_seeds(void) {
    uint8_t bytes[3 + STEP * 12];
    for (uint32_t seed = 0; seed < 8; seed++) {
        bool host = seed < 4;
        uint8_t seats = (uint8_t)(2 + seed % 3);
        bytes[0] = host ? 0 : 1;
        bytes[1] = (uint8_t)(seats - 1);
        bytes[2] = 59;
        for (uint32_t i = 0; i < 12; i++) {
            uint8_t *s = bytes + 3 + i * STEP;
            uint8_t origin = host ? (uint8_t)(1 + i % (seats - 1u)) : (uint8_t)(i % seats);
            s[0] = (uint8_t)(i % 5 == 4 ? 1 : i % 7 == 6 ? 3 : i % 4 == 1 ? 4 : i % 4 == 3 ? 5 : 0);
            s[1] = host ? origin : 0;
            s[2] = origin;
            s[3] = (uint8_t)(1 + i / 2);
            s[4] = 0;
            s[5] = (uint8_t)(i & 1u);
            s[6] = 1;
            s[7] = (uint8_t)(i % 3 == 0 ? 0 : 1);
        }
        fuzz_seed_write("cues", seed, bytes, sizeof(bytes));
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    if (fuzz_seed_dir()) {
        write_seeds();
        exit(0);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 3) {
        return 0;
    }
    uint32_t seats = 1 + data[1] % BODY_SYNC_SEATS_MAX;
    uint8_t seat = (uint8_t)(data[0] % seats);
    uint32_t tick_hz = 1 + (data[2] % 4 == 0 ? 999u : data[2]);
    body_sync_cues_t cues;
    FUZZ_CHECK(body_sync_cues_init(&cues, seat, seats, tick_hz));
    model_t m = {.seat = seat, .seats = (uint8_t)seats, .host = seat == BODY_SYNC_SEAT_HOST, .cap = cap_of(tick_hz), .far = far_of(tick_hz)};
    FUZZ_CHECK(m.cap >= 1);
    FUZZ_CHECK(m.far < 0x80000000u);
    uint32_t tick = 0, now = 0;
    for (size_t at = 3; at + STEP <= size; at += STEP) {
        const uint8_t *s = data + at;
        tick += s[5] & 3u ? (uint32_t)(s[5] & 3u) - 1u : 0u;
        now += s[6] & 1u;
        uint8_t from = s[1] % (BODY_SYNC_SEATS_MAX + 1u);
        body_sync_cue_id_t id = {.origin = (uint8_t)(s[2] % (BODY_SYNC_SEATS_MAX + 1u)), .sequence = (uint16_t)(s[3] | (s[4] << 8))};
        /* bits 2-5: how far, bit 6: half the circle further, bit 7: back */
        uint32_t off = (uint32_t)(s[5] >> 2 & 0x0Fu) + ((s[5] & 0x40u) ? 0x7FFFFFF0u : 0u);
        uint32_t cue_tick = (s[5] & 0x80u) ? tick - off : tick + off;
        /* bit 0: known, bits 1-3: how far from `tick` (on, inside, at and past the far bound, the
           half circle, or a few ticks), bit 4: back */
        const uint32_t spans[8] = {0, 1, m.far - 1u, m.far, m.far + 1u, 0x80000000u, 0x7FFFFFF0u, 37};
        uint32_t span = spans[s[7] >> 1 & 7u];
        body_sync_cue_picture_t picture = {.known = (s[7] & 1u) != 0, .tick = (s[7] & 0x10u) ? tick - span : tick + span};
        switch (s[0] % 6) {
        case 0: {
            body_sync_cue_verdict_t expected = predict_take(&m, from, id, cue_tick, now, picture);
            FUZZ_CHECK(body_sync_cues_take(&cues, from, id, cue_tick, now, picture) == expected);
            break;
        }
        case 1: {
            uint16_t expected = predict_make(&m, tick);
            body_sync_cue_id_t out = {0, 0};
            bool made = body_sync_cues_make(&cues, tick, &out);
            FUZZ_CHECK(made == (expected != 0));
            FUZZ_CHECK(!made || (out.origin == seat && out.sequence == expected));
            break;
        }
        case 2:
            body_sync_cues_reset(&cues, from);
            if (from < BODY_SYNC_SEATS_MAX && from != seat) {
                m.heard[from] = (shadow_t){0};
                m.relay_any[from] = false;
                m.held[from].n = 0;
            }
            break;
        case 3: {
            bool known = (s[7] & 0x20u) == 0;
            uint32_t expected = predict_relay(&m, id.origin, known, cue_tick, now);
            FUZZ_CHECK(body_sync_cues_relay_tick(&cues, id.origin, known, cue_tick, now) == expected);
            break;
        }
        case 4: {
            body_sync_cue_held_t want, got;
            bool expected = predict_hold(&m, (body_sync_cue_held_t){.id = id, .tick = cue_tick, .since = now}, &want);
            FUZZ_CHECK(body_sync_cues_hold(&cues, id, cue_tick, now, &got) == expected);
            FUZZ_CHECK(!expected || same_cue(&got, &want));
            break;
        }
        default: {
            body_sync_cue_held_t want, got;
            bool want_early = false, got_early = false;
            bool expected = predict_release(&m, id.origin, picture, now, s[1], &want, &want_early);
            FUZZ_CHECK(body_sync_cues_release(&cues, id.origin, picture, now, s[1], &got, &got_early) == expected);
            FUZZ_CHECK(!expected || (same_cue(&got, &want) && got_early == want_early));
            FUZZ_CHECK(!expected || got_early || predict_due(picture, got.tick));
            break;
        }
        }
        check_held(&cues, &m);
    }
    return 0;
}
