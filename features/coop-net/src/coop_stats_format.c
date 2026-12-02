#include "features/coop_net/coop_session.h"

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

/* Rates only for a seat whose counters kept counting: a seat taken again starts at zero. */
static bool comparable(const coop_seat_stats_t *now, const coop_seat_stats_t *before) {
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        if (now->sent_bytes[lane] < before->sent_bytes[lane] || now->received_bytes[lane] < before->received_bytes[lane]) {
            return false;
        }
    }
    return true;
}

static void bytes_line(text_t *t, const char *label, const char *dir, const uint64_t *now, const uint64_t *before, double dt_s) {
    uint64_t all = 0, all_before = 0;
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        all += now[lane];
        all_before += before ? before[lane] : 0;
    }
    if (before) {
        put(t, "%s %s %.1f KB/s", label, dir, (double)(all - all_before) / dt_s / 1000.0);
        for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
            put(t, " %s %.1f", LANE_LABEL[lane], (double)(now[lane] - before[lane]) / dt_s / 1000.0);
        }
    } else {
        put(t, "%s %s total %llu B", label, dir, (unsigned long long)all);
        for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
            put(t, " %s %llu", LANE_LABEL[lane], (unsigned long long)now[lane]);
        }
    }
    put(t, "\n");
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
        const coop_seat_stats_t *b = before && dt_s > 0.0 && before->path[seat] && comparable(s, &before->seats[seat]) ? &before->seats[seat] : NULL;
        char label[8];
        (void)snprintf(label, sizeof(label), seat == COOP_SEAT_HOST ? "h" : "g%u", seat);
        put(&t, "%s rtt ", label);
        if (s->rtt_ms >= 0.0F) {
            put(&t, "%.1f", (double)s->rtt_ms);
        } else {
            put(&t, "-");
        }
        if (s->rtt_jitter_ms >= 0.0F) {
            put(&t, " +-%.1f", (double)s->rtt_jitter_ms);
        }
        put(&t, " ms");
        put(&t, " loss %.1f%% queue rel %u B unrel %u B\n", (double)(s->loss * 100.0F), s->reliable_queued_bytes, s->unreliable_queued_bytes);
        bytes_line(&t, label, "up", s->sent_bytes, b ? b->sent_bytes : NULL, dt_s);
        bytes_line(&t, label, "down", s->received_bytes, b ? b->received_bytes : NULL, dt_s);
        put(&t, "%s packets sent %u recv %u stale %u\n", label, s->state_sent, s->state_received, s->state_stale);
    }
    return t.length;
}

static uint64_t all_lanes(const uint64_t *bytes) {
    uint64_t all = 0;
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        all += bytes[lane];
    }
    return all;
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
        const coop_seat_stats_t *b = before && dt_s > 0.0 && before->path[seat] && comparable(s, &before->seats[seat]) ? &before->seats[seat] : NULL;
        if (seat == COOP_SEAT_HOST) {
            put(&t, "h ");
        } else {
            put(&t, "g%u ", seat);
        }
        if (s->rtt_ms >= 0.0F) {
            put(&t, "%.0f ms", (double)s->rtt_ms);
        } else {
            put(&t, "- ms");
        }
        put(&t, "  %.1f%%  ", (double)(s->loss * 100.0F));
        uint64_t down = all_lanes(s->received_bytes), up = all_lanes(s->sent_bytes);
        if (b) {
            put(&t, "dn %.1f up %.1f KB/s", (double)(down - all_lanes(b->received_bytes)) / dt_s / 1000.0,
                (double)(up - all_lanes(b->sent_bytes)) / dt_s / 1000.0);
        } else {
            put(&t, "dn %llu up %llu B", (unsigned long long)down, (unsigned long long)up);
        }
        put(&t, "  q %u B\n", s->reliable_queued_bytes);
    }
    return t.length;
}
