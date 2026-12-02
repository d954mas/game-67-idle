#include "features/coop_net/coop_session.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>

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

static const char *const LANE_LABEL[COOP_LANE_COUNT] = {"state", "rec", "base"};

/* Unknown values are negative; a value that is not a number is no better. */
static bool known(float v) { return isfinite(v) && v >= 0.0F; }

static uint64_t add_saturated(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

/* All lanes, or their change since `before` (NULL: the totals); never wraps. */
static uint64_t lanes(const uint64_t *now, const uint64_t *before) {
    uint64_t all = 0;
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        all = add_saturated(all, now[lane] - (before ? before[lane] : 0));
    }
    return all;
}

/* Rates only for a seat whose counters kept counting (a seat taken again starts at zero), over
   an interval that is a positive number of seconds. */
static const coop_seat_stats_t *earlier(const coop_seat_stats_t *now, const coop_session_stats_t *before, uint8_t seat, double dt_s) {
    if (!before || !before->path[seat] || !isfinite(dt_s) || !(dt_s > 0.0)) {
        return NULL;
    }
    const coop_seat_stats_t *b = &before->seats[seat];
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        if (now->sent_bytes[lane] < b->sent_bytes[lane] || now->received_bytes[lane] < b->received_bytes[lane]) {
            return NULL;
        }
    }
    /* A positive interval can still be too short for a finite rate (a subnormal one); the
       lanes' sum bounds each lane's rate. */
    if (!isfinite((double)lanes(now->sent_bytes, b->sent_bytes) / dt_s) || !isfinite((double)lanes(now->received_bytes, b->received_bytes) / dt_s)) {
        return NULL;
    }
    return b;
}

static double kb_per_s(uint64_t bytes, double dt_s) { return (double)bytes / dt_s / 1000.0; }

static void bytes_line(text_t *t, const char *label, const char *dir, const uint64_t *now, const uint64_t *before, double dt_s) {
    if (before) {
        put(t, "%s %s %.1f KB/s", label, dir, kb_per_s(lanes(now, before), dt_s));
        for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
            put(t, " %s %.1f", LANE_LABEL[lane], kb_per_s(now[lane] - before[lane], dt_s));
        }
    } else {
        put(t, "%s %s total %llu B", label, dir, (unsigned long long)lanes(now, NULL));
        for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
            put(t, " %s %llu", LANE_LABEL[lane], (unsigned long long)now[lane]);
        }
    }
    put(t, "\n");
}

static void percent(text_t *t, float share) {
    if (known(share)) {
        put(t, "%.1f%%", (double)share * 100.0);
    } else {
        put(t, "-");
    }
}

uint32_t coop_session_stats_format(char *out, uint32_t capacity, const coop_session_stats_t *now, const coop_session_stats_t *before,
                                   double dt_s) {
    text_t t = {.out = out, .capacity = out ? capacity : 0};
    if (t.capacity > 0) {
        out[0] = '\0';
    }
    if (!now) {
        return 0;
    }
    if (now->seat == COOP_SEAT_NONE) {
        put(&t, "net %s not seated tick %u\n", now->host ? "host" : "guest", now->tick);
    } else {
        put(&t, "net %s seat %u tick %u\n", now->host ? "host" : "guest", now->seat, now->tick);
    }
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        if (!now->path[seat]) {
            continue;
        }
        const coop_seat_stats_t *s = &now->seats[seat];
        const coop_seat_stats_t *b = earlier(s, before, seat, dt_s);
        char label[8];
        (void)snprintf(label, sizeof(label), seat == COOP_SEAT_HOST ? "h" : "g%u", seat);
        put(&t, "%s rtt ", label);
        if (known(s->rtt_ms)) {
            put(&t, "%.1f", (double)s->rtt_ms);
        } else {
            put(&t, "-");
        }
        if (known(s->rtt_jitter_ms)) {
            put(&t, " +-%.1f", (double)s->rtt_jitter_ms);
        }
        put(&t, " ms loss ");
        percent(&t, s->loss);
        put(&t, " queue rel %u B unrel %u B\n", s->reliable_queued_bytes, s->unreliable_queued_bytes);
        bytes_line(&t, label, "up", s->sent_bytes, b ? b->sent_bytes : NULL, dt_s);
        bytes_line(&t, label, "down", s->received_bytes, b ? b->received_bytes : NULL, dt_s);
        put(&t, "%s packets sent %u recv %u stale %u flooded %u refused %u\n", label, s->state_sent, s->state_received, s->state_stale, s->state_flooded,
            s->state_refused);
        if (s->pace_interval > 0) {
            put(&t, "%s pace every %u ticks budget %u B\n", label, s->pace_interval, s->pace_budget);
        }
    }
    return t.length;
}

uint32_t coop_session_stats_format_compact(char *out, uint32_t capacity, const coop_session_stats_t *now, const coop_session_stats_t *before,
                                           double dt_s) {
    text_t t = {.out = out, .capacity = out ? capacity : 0};
    if (t.capacity > 0) {
        out[0] = '\0';
    }
    if (!now) {
        return 0;
    }
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        if (!now->path[seat]) {
            continue;
        }
        const coop_seat_stats_t *s = &now->seats[seat];
        const coop_seat_stats_t *b = earlier(s, before, seat, dt_s);
        if (seat == COOP_SEAT_HOST) {
            put(&t, "h ");
        } else {
            put(&t, "g%u ", seat);
        }
        if (known(s->rtt_ms)) {
            put(&t, "%.0f ms  ", (double)s->rtt_ms);
        } else {
            put(&t, "- ms  ");
        }
        percent(&t, s->loss);
        if (b) {
            put(&t, "  dn %.1f up %.1f KB/s", kb_per_s(lanes(s->received_bytes, b->received_bytes), dt_s), kb_per_s(lanes(s->sent_bytes, b->sent_bytes), dt_s));
        } else {
            put(&t, "  dn %llu up %llu B", (unsigned long long)lanes(s->received_bytes, NULL), (unsigned long long)lanes(s->sent_bytes, NULL));
        }
        put(&t, "  q %u B", s->reliable_queued_bytes);
        if (s->pace_interval > 1) {
            put(&t, "  1/%u", s->pace_interval);
        }
        put(&t, "\n");
    }
    return t.length;
}
