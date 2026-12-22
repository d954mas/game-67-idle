#include "features/coop_net/coop_rate.h"

#include <math.h>
#include <string.h>

/* Long enough to hold several ticks and one of Steam's 100 ms ping samples. */
#define LOOK_S 0.2
/* A route may change for good: the least round trip is forgotten after one to two of these. */
#define WINDOW_S 15.0
/* Loss is judged over this long, so that one burst of a radio link does not pass for a full queue. */
#define LOSS_S 2.0
#define STEP_BYTES_PER_S 400.0
/* Below what voice alone may take of a narrow path, or talk without paint would never raise it. */
#define USED 0.4
/* No packet for this long and then many at once is a peer that froze, not a channel that lost them. */
#define FREEZE_S 1.0
/* A path that does not use its rate proves nothing: it rises again only after this long without a queue. */
#define CLEAR_S 5.0
/* This many cuts in a row that did not shorten the round trip: the route is longer now, the queue is not ours. */
#define VAIN_CUTS 4U

void coop_rate_reset(coop_rate_t *path) { memset(path, 0, sizeof(*path)); }

static void start(coop_rate_t *path, const coop_rate_config_t *config, const coop_rate_sample_t *now) {
    coop_rate_reset(path);
    path->live = true;
    path->rate = config->max_bytes_per_s;
    path->ping_ms = (double)now->ping_ms;
    path->least_ms[0] = path->least_ms[1] = (double)INFINITY;
    path->window_s = path->hold_s = path->loss_s = path->arrive_s = path->busy_s = now->now_s;
    path->arrived = now->arrived;
    path->lost = now->lost;
    path->seen = *now;
}

static void note_least(coop_rate_t *path, double ping_ms, double now_s) {
    if (now_s - path->window_s >= WINDOW_S) {
        path->least_ms[1] = path->least_ms[0];
        path->least_ms[0] = (double)INFINITY;
        path->window_s = now_s;
    }
    path->least_ms[0] = fmin(path->least_ms[0], ping_ms);
}

/* Share of the state packets lost over the last whole LOSS_S; zero until it is over. */
static double heavy_loss(coop_rate_t *path, const coop_rate_sample_t *now, bool arrived_any) {
    const bool froze = arrived_any && now->now_s - path->arrive_s >= FREEZE_S;
    path->arrive_s = arrived_any ? now->now_s : path->arrive_s;
    if (froze) {
        path->loss_s = now->now_s;
        path->lost = now->lost;
        path->arrived = now->arrived;
    }
    if (now->now_s - path->loss_s < LOSS_S) {
        return 0.0;
    }
    const double lost = now->lost - path->lost, arrived = now->arrived - path->arrived;
    path->loss_s = now->now_s;
    path->lost = now->lost;
    path->arrived = now->arrived;
    const double share = lost + arrived >= 10.0 ? lost / (lost + arrived) : 0.0;
    return share > COOP_RATE_LOSS_HIGH ? share : 0.0;
}

bool coop_rate_update(coop_rate_t *path, const coop_rate_config_t *config, const coop_rate_sample_t *now) {
    if (!path->live || now->handed_bytes < path->seen.handed_bytes) {
        start(path, config, now);
        return true;
    }
    const double dt = now->now_s - path->seen.now_s;
    if (dt < LOOK_S || now->ping_ms < 0.0F) {
        return false;
    }
    const double took = (double)(now->handed_bytes - path->seen.handed_bytes) + (double)path->seen.queued_bytes - (double)now->queued_bytes;
    const double carried = fmax(0.0, took) / dt;
    path->carried = path->carried > 0.0 ? 0.6 * path->carried + 0.4 * carried : carried;
    const double ping_ms = (double)now->ping_ms;
    /* A queue that grows by a second a second takes twice what the path carries. */
    const double growth = path->ping_ms >= 0.0 ? (ping_ms - path->ping_ms) / (1000.0 * dt) : 0.0;
    const bool arrived_any = now->arrived != path->seen.arrived;
    path->ping_ms = ping_ms;
    path->seen = *now;
    note_least(path, ping_ms, now->now_s);
    const double queue_ms = ping_ms - fmin(path->least_ms[0], path->least_ms[1]);
    const double loss = heavy_loss(path, now, arrived_any);
    const bool queued = queue_ms > COOP_RATE_QUEUE_HIGH_MS, twice = queued && path->queued;
    path->queued = queued;
    if (queued) {
        path->busy_s = now->now_s;
    } else {
        path->cuts = 0;
    }
    if (now->now_s < path->hold_s) {
        return false;
    }
    const double before = path->rate;
    if (loss > 0.0 || (twice && growth > -0.05)) {
        const double carries = fmin(path->rate, path->carried) * (1.0 - loss) / (1.0 + fmin(3.0, fmax(0.0, growth)));
        path->knee = carries;
        path->rate = carries * (1.0 - fmin(0.5, fmax(0.15, queue_ms / 1000.0)));
        path->hold_s = now->now_s + 0.4 + ping_ms / 1000.0;
        path->busy_s = now->now_s;
        if (queued) {
            path->first_cut_ms = path->cuts == 0 ? ping_ms : path->first_cut_ms;
            if (++path->cuts >= VAIN_CUTS && ping_ms > path->first_cut_ms - COOP_RATE_QUEUE_LOW_MS) {
                path->least_ms[0] = path->least_ms[1] = ping_ms;
                path->cuts = 0;
            }
        }
    } else if (queue_ms < COOP_RATE_QUEUE_LOW_MS && path->carried > USED * path->rate) {
        /* Equal steps up and proportional steps down are what evens out paths that share a queue.
           Far from the last knee the channel is another one now: hurry. */
        const bool near = path->knee > 0.0 && path->rate > 0.8 * path->knee && path->rate < 1.2 * path->knee;
        path->rate = (near ? 1.0 : 1.06) * path->rate + STEP_BYTES_PER_S;
    } else if (queue_ms < COOP_RATE_QUEUE_LOW_MS && now->now_s - path->busy_s > CLEAR_S) {
        path->rate += STEP_BYTES_PER_S;
    }
    path->rate = fmin(fmax(path->rate, config->min_bytes_per_s), config->max_bytes_per_s);
    return path->rate != before;
}

uint32_t coop_rate_bytes_per_s(const coop_rate_t *path, const coop_rate_config_t *config) {
    return path->live ? (uint32_t)path->rate : config->max_bytes_per_s;
}
