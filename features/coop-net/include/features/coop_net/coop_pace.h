#ifndef FEATURES_COOP_NET_COOP_PACE_H
#define FEATURES_COOP_NET_COOP_PACE_H

#include <stdbool.h>
#include <stdint.h>

#include "features/coop_net/coop_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How often and how large a side's state packets to each seat should be, so a channel that
   carries less than the game sends stays playable. Plain data, no session: the game feeds it
   the session's stats once a tick and asks per seat whether this tick sends and how many
   bytes the packet may take. Any sender can use it, or replace it.

   Signal: the bytes the link holds back on the path (unreliable_queued_bytes), over the rate
   this side has been handing state to it. A queue that takes longer than
   COOP_PACE_QUEUE_HIGH_TICKS to drain means the path carries less than is sent; it is the
   transport's own measurement, seen the tick the channel saturates, before any round trip
   grows or any packet is dropped, and it falls to zero once sending is back under the rate.

   Steps down, each at least a hold (four ticks, or two round trips) after the last change:
   the interval grows from 1 tick to interval_max, then the budget falls by 0.7 a step to
   budget_min. Steps up, one at a time, after a clear queue for the clear time: the budget
   back to budget_max, then the interval back to 1. Each step up is a probe until the next one:
   a full queue before then, however late, doubles the clear time (to COOP_PACE_CLEAR_MAX_S),
   so a channel just under a step's rate is probed ever more rarely; nothing shrinks it but a
   queue that stayed empty for COOP_PACE_CLEAR_MAX_S, which returns it to COOP_PACE_CLEAR_MIN_S.
   Time may start anywhere and must not go back. */

#define COOP_PACE_QUEUE_HIGH_TICKS 3.0
#define COOP_PACE_STEP 0.7
#define COOP_PACE_CLEAR_MIN_S 2.0
#define COOP_PACE_CLEAR_MAX_S 32.0

typedef struct coop_pace_config {
    uint32_t tick_hz;      /* this side's ticks per second, 1..65535 */
    uint32_t budget_max;   /* bytes of one state packet at full pace, at least budget_min */
    uint32_t budget_min;   /* the smallest packet the sender can still fill usefully, at least 1 */
    uint32_t interval_max; /* the longest spacing in ticks, 1..COOP_IDLE_TICKS_MAX; zero: 2 */
} coop_pace_config_t;

typedef struct coop_pace_path {
    bool live;
    uint32_t interval;
    uint32_t budget;
    double changed_s; /* the last step */
    bool clear;       /* the queue has kept up since clear_since_s */
    double clear_since_s;
    double clear_s; /* how long the queue must stay clear before a step up */
    bool probing;   /* the last step up (at probe_s): any saturation before the next counts against it */
    bool empty;     /* the queue has been empty since empty_since_s */
    double empty_since_s;
    double probe_s;
    uint64_t state_bytes; /* the session's count at the last look */
    double seen_s;
    double bytes_per_s; /* state handed to the path, smoothed; 0 unknown */
    float queue_ticks;  /* the last look: how long the path's queue takes to drain */
    float rtt_min_ms;   /* the least round trip seen: the hold between steps, which queueing inflates */
} coop_pace_path_t;

typedef struct coop_pace {
    coop_pace_config_t config;
    coop_pace_path_t path[COOP_SEATS_MAX];
} coop_pace_t;

/* False when the config is out of range. Every path starts at full pace. */
bool coop_pace_init(coop_pace_t *pace, const coop_pace_config_t *config);

/* One look at every path, once a tick; a path that is gone starts over at full pace. */
void coop_pace_update(coop_pace_t *pace, const coop_session_stats_t *stats, double now_s);

/* Whether `tick` carries a state packet to `seat`: every interval-th tick. */
bool coop_pace_due(const coop_pace_t *pace, uint8_t seat, uint32_t tick);
/* Bytes the packet to `seat` may take. */
uint32_t coop_pace_budget(const coop_pace_t *pace, uint8_t seat);
uint32_t coop_pace_interval(const coop_pace_t *pace, uint8_t seat);
/* The longest interval of any path: what coop_session_set_idle_ticks should get, so the
   session adds no empty packets between a paced path's own. */
uint32_t coop_pace_idle_ticks(const coop_pace_t *pace);
/* Writes each live path's interval and budget into `stats` (pace_interval, pace_budget), so the
   overlay that prints the stats shows the pace. */
void coop_pace_annotate(const coop_pace_t *pace, coop_session_stats_t *stats);

#ifdef __cplusplus
}
#endif

#endif
