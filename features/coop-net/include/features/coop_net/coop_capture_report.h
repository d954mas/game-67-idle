#ifndef FEATURES_COOP_NET_COOP_CAPTURE_REPORT_H
#define FEATURES_COOP_NET_COOP_CAPTURE_REPORT_H

#include <stdbool.h>
#include <stdint.h>

#include "features/coop_net/coop_session.h"

/* Traffic of a co-op session from a net-link capture (net_link_capture.h): bytes per second
   each endpoint sent and received, mean over the recording and worst over a window, per lane.

   The capture's tag names the endpoint: each endpoint's link is attached with its seat as the
   tag (the host 0, guest N as N), so one file holds a whole session. Sizes are the session's
   messages, its headers included and the transport's framing not.

   A capture is a file like any other: a record with a tag past COOP_SEATS_MAX, a lane the
   session does not have, or a time that is not a number or goes back is refused and counted,
   never trusted, and a record the reader cannot parse ends the read with `cut` set. */

typedef struct coop_capture_flow {
    uint64_t bytes[COOP_LANE_COUNT];
    uint32_t messages;
    double mean_bytes_per_s;  /* all lanes over the recording's span */
    double worst_bytes_per_s; /* all lanes, the fullest window */
    double worst_lane_bytes_per_s[COOP_LANE_COUNT]; /* each lane's own fullest window */
} coop_capture_flow_t;

typedef struct coop_capture_report {
    double window_s;
    double first_s, last_s; /* the recording's span: rates divide by last - first + window_s */
    uint32_t records;       /* taken */
    uint32_t refused;       /* out of range: not counted */
    bool cut;               /* the read stopped on a damaged record */
    bool seen[COOP_SEATS_MAX];
    coop_capture_flow_t up[COOP_SEATS_MAX];   /* what endpoint N's link sent */
    coop_capture_flow_t down[COOP_SEATS_MAX]; /* what endpoint N's link delivered to it */
} coop_capture_report_t;

/* Reads the capture at `path` with windows of `window_s` seconds (0: one second). False when the
   file is not a readable capture; a damaged record later in it is reported through `cut`. */
bool coop_capture_report_read(const char *path, double window_s, coop_capture_report_t *out);

/* The report as labelled lines: per endpoint, up and down, mean and worst bytes per second and
   the lanes' worst. Same rules as coop_session_stats_format for the buffer. */
uint32_t coop_capture_report_format(char *out, uint32_t capacity, const coop_capture_report_t *report);

#endif
