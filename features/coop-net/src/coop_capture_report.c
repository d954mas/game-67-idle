#include "features/coop_net/coop_capture_report.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "features/net_link/net_link_capture.h"

/* A capture stamps whole microseconds and the reader hands them on as time_us * 1e-6, which
   rounds back to the same integer below 2^51 us (about 71 years). Windows are placed on those
   integers: a difference of doubles can put a record a microsecond into the next window back
   into the last one. */
#define STAMP_US_MAX 2251799813685248.0 /* 2^51 */

static bool stamp_us(double time_s, uint64_t *us) {
    double v = time_s * 1e6;
    if (!(v >= 0.0 && v <= STAMP_US_MAX)) {
        return false;
    }
    *us = (uint64_t)llround(v);
    return true;
}

static uint64_t add_saturated(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

/* The window being filled for one endpoint and direction. */
typedef struct window {
    uint64_t index;
    uint64_t bytes;
    uint64_t lane[NET_LINK_LANES_MAX];
} window_t;

static void close_window(coop_capture_flow_t *flow, const window_t *w, double window_s) {
    double all = (double)w->bytes / window_s;
    flow->worst_bytes_per_s = all > flow->worst_bytes_per_s ? all : flow->worst_bytes_per_s;
    for (int lane = 0; lane < NET_LINK_LANES_MAX; lane++) {
        double r = (double)w->lane[lane] / window_s;
        flow->worst_lane_bytes_per_s[lane] = r > flow->worst_lane_bytes_per_s[lane] ? r : flow->worst_lane_bytes_per_s[lane];
    }
}

bool coop_capture_report_read(const char *path, double window_s, coop_capture_report_t *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->window_s = window_s == 0.0 ? 1.0 : window_s;
    if (!(out->window_s >= COOP_CAPTURE_WINDOW_MIN_S && out->window_s <= COOP_CAPTURE_WINDOW_MAX_S)) {
        return false;
    }
    net_link_capture_reader_t *reader = path ? net_link_capture_reader_open(path) : NULL;
    if (!reader) {
        return false;
    }
    /* Whole microseconds; the window's rates divide by that length. */
    uint64_t window_us = (uint64_t)llround(out->window_s * 1e6);
    out->window_s = (double)window_us * 1e-6;
    window_t open[COOP_SEATS_MAX][2];
    memset(open, 0, sizeof(open));
    uint64_t first_us = 0, last_us = 0;
    net_link_capture_record_t r;
    while (net_link_capture_reader_next(reader, &r)) {
        bool sent = r.direction == NET_LINK_CAPTURE_OUT;
        uint64_t us = 0;
        if (r.tag >= COOP_SEATS_MAX || r.lane >= NET_LINK_LANES_MAX || r.direction > NET_LINK_CAPTURE_IN || !stamp_us(r.time_s, &us) ||
            (out->has_first && us < last_us)) {
            out->refused = add_saturated(out->refused, 1);
            continue;
        }
        if (!out->has_first) {
            out->has_first = true;
            first_us = us;
            out->first_s = (double)us * 1e-6;
        }
        last_us = us;
        out->last_s = (double)us * 1e-6;
        uint64_t index = (us - first_us) / window_us;
        out->records = add_saturated(out->records, 1);
        out->seen[r.tag] = true;
        coop_capture_flow_t *flow = sent ? &out->up[r.tag] : &out->down[r.tag];
        window_t *w = &open[r.tag][sent ? 0 : 1];
        if (index != w->index) {
            close_window(flow, w, out->window_s);
            *w = (window_t){.index = index};
        }
        w->bytes = add_saturated(w->bytes, r.size);
        w->lane[r.lane] = add_saturated(w->lane[r.lane], r.size);
        flow->bytes[r.lane] = add_saturated(flow->bytes[r.lane], r.size);
        flow->messages = add_saturated(flow->messages, 1);
    }
    out->cut = net_link_capture_reader_failed(reader);
    net_link_capture_reader_close(reader);
    /* The mean is over the recording alone, so the peak's window never changes it; a recording of
       one instant has no rate. */
    double span = out->has_first ? out->last_s - out->first_s : 0.0;
    for (int tag = 0; tag < COOP_SEATS_MAX; tag++) {
        for (int dir = 0; dir < 2; dir++) {
            coop_capture_flow_t *flow = dir == 0 ? &out->up[tag] : &out->down[tag];
            close_window(flow, &open[tag][dir], out->window_s);
            uint64_t all = 0;
            for (int lane = 0; lane < NET_LINK_LANES_MAX; lane++) {
                all = add_saturated(all, flow->bytes[lane]);
                flow->mean_lane_bytes_per_s[lane] = span > 0.0 ? (double)flow->bytes[lane] / span : 0.0;
            }
            flow->mean_bytes_per_s = span > 0.0 ? (double)all / span : 0.0;
        }
    }
    return true;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 4, 5)))
#endif
static void put(char *out, uint32_t capacity, uint32_t *length, const char *format, ...) {
    if (capacity == 0 || *length + 1 >= capacity) {
        return;
    }
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out + *length, capacity - *length, format, args);
    va_end(args);
    if (n > 0) {
        uint32_t room = capacity - *length - 1;
        *length += (uint32_t)n < room ? (uint32_t)n : room;
    }
}

uint32_t coop_capture_report_format(char *out, uint32_t capacity, const coop_capture_report_t *report) {
    uint32_t length = 0;
    if (!out) {
        capacity = 0;
    } else if (capacity > 0) {
        out[0] = '\0';
    }
    if (!report) {
        return 0;
    }
    put(out, capacity, &length, "capture %.2f s, window %.3f s, %llu records, %llu refused%s\n", report->has_first ? report->last_s - report->first_s : 0.0,
        report->window_s, (unsigned long long)report->records, (unsigned long long)report->refused, report->cut ? ", cut short by a damaged record" : "");
    static const char *const lane_label[NET_LINK_LANES_MAX] = {"state", "rec", "base", "x3", "x4", "x5", "x6", "x7"};
    for (int tag = 0; tag < COOP_SEATS_MAX; tag++) {
        if (!report->seen[tag]) {
            continue;
        }
        for (int dir = 0; dir < 2; dir++) {
            const coop_capture_flow_t *f = dir == 0 ? &report->up[tag] : &report->down[tag];
            char label[8];
            (void)snprintf(label, sizeof(label), tag == 0 ? "host" : "g%d", tag);
            put(out, capacity, &length, "%s %s mean %.1f KB/s worst %.1f KB/s messages %llu\n", label, dir == 0 ? "up" : "down", f->mean_bytes_per_s / 1000.0,
                f->worst_bytes_per_s / 1000.0, (unsigned long long)f->messages);
            for (int lane = 0; lane < NET_LINK_LANES_MAX; lane++) {
                if (lane >= COOP_LANE_COUNT && f->bytes[lane] == 0) {
                    continue; /* an extra lane shows only when it carried something */
                }
                put(out, capacity, &length, "%s %s %llu B mean %.1f worst %.1f KB/s", lane == 0 ? " " : " |", lane_label[lane],
                    (unsigned long long)f->bytes[lane], f->mean_lane_bytes_per_s[lane] / 1000.0, f->worst_lane_bytes_per_s[lane] / 1000.0);
            }
            put(out, capacity, &length, "\n");
        }
    }
    return length;
}
