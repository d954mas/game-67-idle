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

static bool kept_counting(const body_sync_traffic_t *now, const body_sync_traffic_t *before) {
    for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        if (now->sent_bytes[k] < before->sent_bytes[k] || now->received_bytes[k] < before->received_bytes[k]) {
            return false;
        }
    }
    return true;
}

static void kinds(text_t *t, const char *label, const char *dir, const uint64_t *now, const uint64_t *before, double dt_s) {
    uint64_t all = 0, all_before = 0;
    for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        all += now[k];
        all_before += before ? before[k] : 0;
    }
    if (before) {
        put(t, "%s seam %s %.1f KB/s", label, dir, (double)(all - all_before) / dt_s / 1000.0);
        for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
            put(t, " %s %.1f", KIND_LABEL[k], (double)(now[k] - before[k]) / dt_s / 1000.0);
        }
    } else {
        put(t, "%s seam %s total %llu B", label, dir, (unsigned long long)all);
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
    bool rates = before && dt_s > 0.0;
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
    if (rates && c->jumps >= before->census.jumps) {
        uint64_t n = c->jumps - before->census.jumps;
        double sum = c->jump_sum_m - before->census.jump_sum_m;
        put(&t, " %.1f/s mean %.3f m", (double)n / dt_s, n > 0 ? sum / (double)n : 0.0);
    } else {
        put(&t, " mean %.3f m", c->jumps > 0 ? c->jump_sum_m / (double)c->jumps : 0.0);
    }
    put(&t, " max %.3f m\n", (double)c->jump_max_m);
    for (int seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
        if (!now->path[seat]) {
            continue;
        }
        const body_sync_traffic_t *tr = &now->traffic[seat];
        const body_sync_traffic_t *b = rates && before->path[seat] && kept_counting(tr, &before->traffic[seat]) ? &before->traffic[seat] : NULL;
        char label[8];
        (void)snprintf(label, sizeof(label), seat == BODY_SYNC_SEAT_HOST ? "h" : "g%d", seat);
        kinds(&t, label, "out", tr->sent_bytes, b ? b->sent_bytes : NULL, dt_s);
        kinds(&t, label, "in", tr->received_bytes, b ? b->received_bytes : NULL, dt_s);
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
    const body_sync_census_t *c = &now->census;
    put(&t, "bodies %u  local %u  h %u", c->bound, c->local, c->owned[BODY_SYNC_SEAT_HOST]);
    for (int seat = 1; seat < BODY_SYNC_SEATS_MAX; seat++) {
        put(&t, " g%d %u", seat, c->owned[seat]);
    }
    put(&t, "\noffset corrections (hidden) %llu", (unsigned long long)c->jumps);
    if (before && dt_s > 0.0 && c->jumps >= before->census.jumps) {
        put(&t, "  %.1f/s", (double)(c->jumps - before->census.jumps) / dt_s);
    }
    put(&t, "  max %.3f m\n", (double)c->jump_max_m);
    return t.length;
}
