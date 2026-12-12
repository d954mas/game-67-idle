#ifndef FEATURES_COOP_NET_COOP_CAPTURE_REPORT_H
#define FEATURES_COOP_NET_COOP_CAPTURE_REPORT_H

#include <stdbool.h>
#include <stdint.h>

#include "features/coop_net/coop_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Traffic of a co-op session from a net-link capture (net_link_capture.h): bytes per second
   each endpoint sent and received, mean over the recording and worst over a window, per lane.

   The capture's tag names the endpoint: each endpoint's link is attached with its seat as the
   tag (the host 0, guest N as N), so one file holds a whole session. Sizes are the session's
   messages, its headers included and the transport's framing not.

   A capture is a file like any other, damaged in two ways. A record the link's own format
   allows but the session does not (a tag past COOP_SEATS_MAX, a stamp past 2^51 microseconds)
   is refused, counted,
   and the read goes on. A record the link's reader refuses (cut short, a time going back, a lane
   past NET_LINK_LANES_MAX) ends the read with `cut` set: what came before it stands. Lanes past
   COOP_LANE_COUNT are the game's extra lanes (coop_session_config_t.extra_lanes). */

/* The window's range in seconds: below the minimum a rate's division leaves the doubles' range
   for nothing a capture's microsecond stamps can show; above it the worst window says nothing. */
#define COOP_CAPTURE_WINDOW_MIN_S 0.001
#define COOP_CAPTURE_WINDOW_MAX_S 3600.0

typedef struct coop_capture_flow {
    uint64_t bytes[NET_LINK_LANES_MAX]; /* saturate at UINT64_MAX */
    uint64_t messages;
    double mean_bytes_per_s;  /* all lanes over the recording's span */
    double worst_bytes_per_s; /* all lanes, the fullest window */
    double mean_lane_bytes_per_s[NET_LINK_LANES_MAX];
    double worst_lane_bytes_per_s[NET_LINK_LANES_MAX]; /* each lane's own fullest window */
} coop_capture_flow_t;

typedef struct coop_capture_report {
    double window_s;
    bool has_first;         /* a record was taken: first_s and last_s hold */
    double first_s, last_s; /* the recording's span: means divide by last - first (0 when that is 0) */
    uint64_t records;       /* taken */
    uint64_t refused;       /* outside the session's ranges: not counted */
    bool cut;               /* the read stopped on a record the link's reader refused */
    bool seen[COOP_SEATS_MAX];
    coop_capture_flow_t up[COOP_SEATS_MAX];   /* what endpoint N's link sent */
    coop_capture_flow_t down[COOP_SEATS_MAX]; /* what endpoint N's link delivered to it */
} coop_capture_report_t;

/* Reads the capture at `path` with windows of `window_s` seconds (0: one second), rounded to
   whole microseconds as the stamps are; records fall into windows by their integer stamps. False when the
   window is outside [COOP_CAPTURE_WINDOW_MIN_S, COOP_CAPTURE_WINDOW_MAX_S] or not a number, or
   the file is not a readable capture; a damaged record later in it is reported through `cut`. */
bool coop_capture_report_read(const char *path, double window_s, coop_capture_report_t *out);

/* The report as labelled lines: per endpoint, up and down, mean and worst kilobytes per second
   and each lane's bytes, mean and worst. Same rules as coop_session_stats_format for the buffer. */
uint32_t coop_capture_report_format(char *out, uint32_t capacity, const coop_capture_report_t *report);

#ifdef __cplusplus
}
#endif

#endif
