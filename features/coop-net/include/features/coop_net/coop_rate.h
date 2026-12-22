#ifndef FEATURES_COOP_NET_COOP_RATE_H
#define FEATURES_COOP_NET_COOP_RATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How many bytes a second one path carries, for a transport that does not measure it (Steam sends
   at a fixed rate whatever the channel). The answer goes to net_link_set_rate: what does not fit
   then waits in the link's own queue, where lanes share it and coop_pace and the game see it,
   and not in a router, where it only delays everything. Plain data, one per path, no session.

   Signal: the round trip on the wire over the least seen lately is the time spent in the
   network's queues, wherever they are: at the host's own connection, which every path shares, or
   at one guest's. Paths behind one queue see the same delay and give way together, so nobody
   has to know which one it is. Loss counts only when heavy: a radio loses a few packets at any rate.

   A queue over COOP_RATE_QUEUE_HIGH_MS lowers the rate at once to what the path was measured to
   carry, less what drains the queue. A short queue raises it: fast while the traffic uses it,
   slowly while it does not. Time may start anywhere and must not go back. */

#define COOP_RATE_QUEUE_HIGH_MS 60.0
#define COOP_RATE_QUEUE_LOW_MS 30.0
#define COOP_RATE_LOSS_HIGH 0.15

typedef struct coop_rate_config {
    uint32_t min_bytes_per_s; /* what the game cannot do without, at least 1 */
    uint32_t max_bytes_per_s; /* where a path starts and never goes above, at least the least */
} coop_rate_config_t;

/* The path as the sender sees it now. Counts are totals since the path opened. */
typedef struct coop_rate_sample {
    double now_s;
    float ping_ms;         /* net_link_stats: the wire alone, not this side's queue; negative unknown */
    uint64_t handed_bytes; /* given to the link on every lane */
    uint64_t queued_bytes; /* of them not yet carried: net_link_stats, both kinds */
    uint32_t arrived, lost; /* state packets: coop_seat_stats_t */
} coop_rate_sample_t;

typedef struct coop_rate {
    bool live;
    double rate;          /* bytes a second now */
    double carried;       /* bytes a second the path took, smoothed */
    double ping_ms;       /* at the last look */
    double least_ms[2];   /* least round trip of this window and of the one before */
    double window_s;      /* when this window began */
    double hold_s;        /* no change before: the last one has not shown yet */
    double knee;          /* where the last queue began to grow; 0 unknown */
    double loss_s;        /* when the loss count began */
    double arrive_s;      /* when a state packet was last known to arrive */
    double busy_s;        /* last queue or cut */
    double first_cut_ms;  /* round trip at the first of `cuts` */
    uint32_t cuts;        /* in a row under one standing queue */
    bool queued;          /* at the last look */
    coop_rate_sample_t seen;
    uint32_t arrived, lost; /* at loss_s */
} coop_rate_t;

/* Forgets the path: the next look starts at the most. */
void coop_rate_reset(coop_rate_t *path);
/* One look, as often as once a tick. True when the rate changed: set it on the link. */
bool coop_rate_update(coop_rate_t *path, const coop_rate_config_t *config, const coop_rate_sample_t *now);
/* Bytes a second, whole; the most before the first look. */
uint32_t coop_rate_bytes_per_s(const coop_rate_t *path, const coop_rate_config_t *config);

#ifdef __cplusplus
}
#endif

#endif
