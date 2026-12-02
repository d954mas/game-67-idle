#include <math.h>
#include <stdarg.h>
#include <stdio.h>

#include "features/body_sync/body_sync_types.h"

typedef struct text {
    char *out;
    uint32_t capacity;
    uint32_t length;
} text_t;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void put(text_t *t, const char *format, ...) {
    if (t->capacity == 0 || t->length + 1 >= t->capacity) {
        return;
    }
    va_list args;
    va_start(args, format);
    int n = vsnprintf(t->out + t->length, t->capacity - t->length, format, args);
    va_end(args);
    if (n > 0) {
        uint32_t room = t->capacity - t->length - 1;
        t->length += (uint32_t)n < room ? (uint32_t)n : room;
    }
}

/* Short labels for one overlay line; the JSON keys are body_sync_traffic_kind_name's. */
static const char *const KIND_LABEL[BODY_SYNC_TRAFFIC_COUNT] = {"hdr", "copy", "sim", "held", "auth"};


static uint64_t add_saturated(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

/* All kinds, or their change since `before` (NULL: the totals); never wraps. */
static uint64_t kinds_sum(const uint64_t *now, const uint64_t *before) {
    uint64_t all = 0;
    for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        all = add_saturated(all, now[k] - (before ? before[k] : 0));
    }
    return all;
}

/* Rates only while every kind kept counting, and only when they come out finite: a positive
   interval can still be too short (a subnormal one). The kinds' sum bounds each kind's rate. */
static bool kept_counting(const body_sync_traffic_t *now, const body_sync_traffic_t *before, double dt_s) {
    for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        if (now->sent_bytes[k] < before->sent_bytes[k] || now->received_bytes[k] < before->received_bytes[k]) {
            return false;
        }
    }
    return isfinite((double)kinds_sum(now->sent_bytes, before->sent_bytes) / dt_s) &&
           isfinite((double)kinds_sum(now->received_bytes, before->received_bytes) / dt_s);
}

/* An earlier sample to take rates from: one over a positive finite interval, else none. */
static const body_sync_stats_t *rated(const body_sync_stats_t *before, double dt_s) { return before && isfinite(dt_s) && dt_s > 0.0 ? before : NULL; }

/* A correction rate only while both counters kept counting: a seam replaced between the samples
   can pass the old count with a smaller sum. */
static bool corrections_kept_counting(const body_sync_census_t *now, const body_sync_census_t *before, double dt_s) {
    return now->jumps >= before->jumps && isfinite(now->jump_sum_m) && isfinite(before->jump_sum_m) && now->jump_sum_m >= before->jump_sum_m &&
           isfinite((double)(now->jumps - before->jumps) / dt_s);
}

static void metres(text_t *t, const char *label, double m) {
    if (isfinite(m) && m >= 0.0) {
        put(t, " %s %.3f m", label, m);
    } else {
        put(t, " %s - m", label);
    }
}

static double kb_per_s(uint64_t bytes, double dt_s) { return (double)bytes / dt_s / 1000.0; }

static void kinds(text_t *t, const char *label, const char *dir, const uint64_t *now, const uint64_t *before, double dt_s) {
    if (before) {
        put(t, "%s seam %s %.1f KB/s", label, dir, kb_per_s(kinds_sum(now, before), dt_s));
        for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
            put(t, " %s %.1f", KIND_LABEL[k], kb_per_s(now[k] - before[k], dt_s));
        }
    } else {
        put(t, "%s seam %s total %llu B", label, dir, (unsigned long long)kinds_sum(now, NULL));
        for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
            put(t, " %s %llu", KIND_LABEL[k], (unsigned long long)now[k]);
        }
    }
    put(t, "\n");
}

uint32_t body_sync_stats_format(char *out, uint32_t capacity, const body_sync_stats_t *now, const body_sync_stats_t *before, double dt_s) {
    text_t t = {.out = out, .capacity = out ? capacity : 0};
    if (t.capacity > 0) {
        out[0] = '\0';
    }
    if (!now) {
        return 0;
    }
    const body_sync_stats_t *b = rated(before, dt_s);
    const body_sync_census_t *c = &now->census;
    put(&t, "bodies %u local %u owned", c->bound, c->local);
    for (int seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        if (seat == BODY_SYNC_SEAT_HOST) {
            put(&t, " h %u", c->owned[seat]);
        } else {
            put(&t, " g%d %u", seat, c->owned[seat]);
        }
    }
    put(&t, "\n");
    /* Placements the render offset hides: corrections of a copy's physics pose, not jumps drawn. */
    put(&t, "offset corrections (hidden) %llu", (unsigned long long)c->jumps);
    if (b && corrections_kept_counting(c, &b->census, dt_s)) {
        uint64_t n = c->jumps - b->census.jumps;
        put(&t, " %.1f/s", (double)n / dt_s);
        metres(&t, "mean", n > 0 ? (c->jump_sum_m - b->census.jump_sum_m) / (double)n : 0.0);
    } else {
        metres(&t, "mean", c->jumps > 0 ? c->jump_sum_m / (double)c->jumps : 0.0);
    }
    metres(&t, "max", (double)c->jump_max_m);
    put(&t, "\n");
    for (int seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        if (!now->path[seat]) {
            continue;
        }
        const body_sync_traffic_t *tr = &now->traffic[seat];
        const body_sync_traffic_t *was = b && b->path[seat] && kept_counting(tr, &b->traffic[seat], dt_s) ? &b->traffic[seat] : NULL;
        char label[8];
        (void)snprintf(label, sizeof(label), seat == BODY_SYNC_SEAT_HOST ? "h" : "g%d", seat);
        kinds(&t, label, "out", tr->sent_bytes, was ? was->sent_bytes : NULL, dt_s);
        kinds(&t, label, "in", tr->received_bytes, was ? was->received_bytes : NULL, dt_s);
        put(&t, "%s takes %u refused %u reclaims %u returns %u held %u stale %u rejected %u bad %u deferred %llu\n", label, tr->takes,
            tr->take_refusals, tr->reclaims, tr->returns, tr->takes_held, tr->stale, tr->rejected, tr->refused, (unsigned long long)tr->deferred);
    }
    return t.length;
}

uint32_t body_sync_stats_format_compact(char *out, uint32_t capacity, const body_sync_stats_t *now, const body_sync_stats_t *before, double dt_s) {
    text_t t = {.out = out, .capacity = out ? capacity : 0};
    if (t.capacity > 0) {
        out[0] = '\0';
    }
    if (!now) {
        return 0;
    }
    const body_sync_stats_t *b = rated(before, dt_s);
    const body_sync_census_t *c = &now->census;
    put(&t, "bodies %u  local %u  h %u", c->bound, c->local, c->owned[BODY_SYNC_SEAT_HOST]);
    for (int seat = 1; seat < BODY_SYNC_SEATS_MAX; seat++) {
        put(&t, " g%d %u", seat, c->owned[seat]);
    }
    put(&t, "\n");
    put(&t, "offset corrections (hidden) %llu", (unsigned long long)c->jumps);
    if (b && corrections_kept_counting(c, &b->census, dt_s)) {
        put(&t, "  %.1f/s", (double)(c->jumps - b->census.jumps) / dt_s);
    }
    metres(&t, " max", (double)c->jump_max_m);
    put(&t, "\n");
    return t.length;
}
