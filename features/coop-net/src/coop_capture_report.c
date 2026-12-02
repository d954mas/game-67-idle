#include "features/coop_net/coop_capture_report.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "features/net_link/net_link_capture.h"

/* The window being filled for one endpoint and direction. */
typedef struct window {
    int64_t index;
    uint64_t bytes;
    uint64_t lane[COOP_LANE_COUNT];
} window_t;

static void close_window(coop_capture_flow_t *flow, const window_t *w, double window_s) {
    double all = (double)w->bytes / window_s;
    flow->worst_bytes_per_s = all > flow->worst_bytes_per_s ? all : flow->worst_bytes_per_s;
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        double r = (double)w->lane[lane] / window_s;
        flow->worst_lane_bytes_per_s[lane] = r > flow->worst_lane_bytes_per_s[lane] ? r : flow->worst_lane_bytes_per_s[lane];
    }
}

bool coop_capture_report_read(const char *path, double window_s, coop_capture_report_t *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->window_s = window_s > 0.0 && isfinite(window_s) ? window_s : 1.0;
    net_link_capture_reader_t *reader = path ? net_link_capture_reader_open(path) : NULL;
    if (!reader) {
        return false;
    }
    window_t open[COOP_SEATS_MAX][2];
    memset(open, 0, sizeof(open));
    double last = -1.0;
    net_link_capture_record_t r;
    while (net_link_capture_reader_next(reader, &r)) {
        bool sent = r.direction == NET_LINK_CAPTURE_OUT;
        if (r.tag >= COOP_SEATS_MAX || r.lane >= COOP_LANE_COUNT || r.direction > NET_LINK_CAPTURE_IN || !isfinite(r.time_s) || r.time_s < 0.0 ||
            r.time_s < last) {
            out->refused++;
            continue;
        }
        if (out->records == 0) {
            out->first_s = r.time_s;
        }
        last = out->last_s = r.time_s;
        out->records++;
        out->seen[r.tag] = true;
        coop_capture_flow_t *flow = sent ? &out->up[r.tag] : &out->down[r.tag];
        window_t *w = &open[r.tag][sent ? 0 : 1];
        int64_t index = (int64_t)floor((r.time_s - out->first_s) / out->window_s);
        if (index != w->index) {
            close_window(flow, w, out->window_s);
            *w = (window_t){.index = index};
        }
        w->bytes += r.size;
        w->lane[r.lane] += r.size;
        flow->bytes[r.lane] += r.size;
        flow->messages++;
    }
    out->cut = net_link_capture_reader_failed(reader);
    net_link_capture_reader_close(reader);
    double span = out->records > 0 ? out->last_s - out->first_s + out->window_s : out->window_s;
    for (int tag = 0; tag < COOP_SEATS_MAX; tag++) {
        for (int dir = 0; dir < 2; dir++) {
            coop_capture_flow_t *flow = dir == 0 ? &out->up[tag] : &out->down[tag];
            close_window(flow, &open[tag][dir], out->window_s);
            uint64_t all = 0;
            for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
                all += flow->bytes[lane];
            }
            flow->mean_bytes_per_s = (double)all / span;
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
    put(out, capacity, &length, "capture %.2f s, window %.2f s, %u records, %u refused%s\n", report->last_s - report->first_s, report->window_s,
        report->records, report->refused, report->cut ? ", cut short by a damaged record" : "");
    static const char *const lane_label[COOP_LANE_COUNT] = {"state", "rec", "base"};
    for (int tag = 0; tag < COOP_SEATS_MAX; tag++) {
        if (!report->seen[tag]) {
            continue;
        }
        for (int dir = 0; dir < 2; dir++) {
            const coop_capture_flow_t *f = dir == 0 ? &report->up[tag] : &report->down[tag];
            char label[8];
            (void)snprintf(label, sizeof(label), tag == 0 ? "host" : "g%d", tag);
            put(out, capacity, &length, "%s %s mean %.0f B/s worst %.0f B/s messages %u worst by lane:", label, dir == 0 ? "up" : "down",
                f->mean_bytes_per_s, f->worst_bytes_per_s, f->messages);
            for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
                put(out, capacity, &length, " %s %.0f", lane_label[lane], f->worst_lane_bytes_per_s[lane]);
            }
            put(out, capacity, &length, "\n");
        }
    }
    return length;
}
