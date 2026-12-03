#include "features/coop_net/coop_pace.h"

#include <math.h>
#include <string.h>

/* Below one tick of queue the path keeps up: the clear time runs. Between it and the high mark
   nothing moves, so a queue near the edge holds the pace where it is. */
#define COOP_PACE_QUEUE_CLEAR_TICKS 1.0
/* Smoothing of the state rate a tick: about ten ticks, so an interval of two reads as half. */
#define COOP_PACE_RATE_KEEP 0.9

bool coop_pace_init(coop_pace_t *pace, const coop_pace_config_t *config) {
    if (!pace || !config || config->tick_hz < 1 || config->tick_hz > 65535 || config->budget_min < 1 || config->budget_max < config->budget_min ||
        config->interval_max > COOP_IDLE_TICKS_MAX) {
        return false;
    }
    memset(pace, 0, sizeof(*pace));
    pace->config = *config;
    if (pace->config.interval_max == 0) {
        pace->config.interval_max = 2;
    }
    return true;
}

static void start(const coop_pace_t *pace, coop_pace_path_t *path, const coop_seat_stats_t *stats, double now_s) {
    *path = (coop_pace_path_t){
        .live = true,
        .interval = 1,
        .budget = pace->config.budget_max,
        .changed_s = now_s,
        .clear = true,
        .clear_since_s = now_s,
        .clear_s = COOP_PACE_CLEAR_MIN_S,
        .state_bytes = stats->sent_bytes[COOP_LANE_STATE],
        .seen_s = now_s,
    };
}

static void step_down(const coop_pace_t *pace, coop_pace_path_t *path) {
    if (path->interval < pace->config.interval_max) {
        path->interval++;
    } else {
        uint32_t lower = (uint32_t)floor((double)path->budget * COOP_PACE_STEP);
        path->budget = lower > pace->config.budget_min ? lower : pace->config.budget_min;
    }
}

static void step_up(const coop_pace_t *pace, coop_pace_path_t *path) {
    if (path->budget < pace->config.budget_max) {
        double higher = ceil((double)path->budget / COOP_PACE_STEP);
        path->budget = higher < (double)pace->config.budget_max ? (uint32_t)higher : pace->config.budget_max;
    } else if (path->interval > 1) {
        path->interval--;
    }
}

static void look(const coop_pace_t *pace, coop_pace_path_t *path, const coop_seat_stats_t *stats, double now_s) {
    const uint64_t sent = stats->sent_bytes[COOP_LANE_STATE];
    if (sent < path->state_bytes) {
        start(pace, path, stats, now_s); /* the seat was taken again: its counters started over */
        return;
    }
    const double dt = now_s - path->seen_s;
    if (dt > 0.0) {
        const double rate = (double)(sent - path->state_bytes) / dt;
        path->bytes_per_s = path->bytes_per_s > 0.0 ? COOP_PACE_RATE_KEEP * path->bytes_per_s + (1.0 - COOP_PACE_RATE_KEEP) * rate : rate;
        path->state_bytes = sent;
        path->seen_s = now_s;
    }
    const double per_tick = path->bytes_per_s / (double)pace->config.tick_hz;
    const double queued = (double)stats->unreliable_queued_bytes;
    const double queue_ticks = queued <= 0.0 ? 0.0 : per_tick > 0.0 ? queued / per_tick : (double)INFINITY;
    path->queue_ticks = (float)fmin(queue_ticks, 1.0e6);
    if (stats->rtt_ms > 0.0F && (path->rtt_min_ms <= 0.0F || stats->rtt_ms < path->rtt_min_ms)) {
        path->rtt_min_ms = stats->rtt_ms;
    }
    /* The queue the pace answers inflates the round trip it would wait for: the least seen. */
    double hold_s = 4.0 / (double)pace->config.tick_hz;
    if (path->rtt_min_ms > 0.0F && 2.0 * (double)path->rtt_min_ms / 1000.0 > hold_s) {
        hold_s = 2.0 * (double)path->rtt_min_ms / 1000.0;
    }
    const bool at_full = path->interval == 1 && path->budget == pace->config.budget_max;
    const bool at_floor = path->interval == pace->config.interval_max && path->budget == pace->config.budget_min;
    if (queued > 0.0) {
        path->empty = false;
    } else if (!path->empty) {
        path->empty = true;
        path->empty_since_s = now_s;
    }
    if (path->empty && now_s - path->empty_since_s >= COOP_PACE_CLEAR_MAX_S) {
        path->clear_s = COOP_PACE_CLEAR_MIN_S; /* a channel with room to spare for that long forgets */
        path->probing = false;
    }
    if (queue_ticks > COOP_PACE_QUEUE_HIGH_TICKS) {
        path->clear = false;
        if (path->probing) {
            path->clear_s = fmin(2.0 * path->clear_s, COOP_PACE_CLEAR_MAX_S);
            path->probing = false;
        }
        if (!at_floor && now_s - path->changed_s >= hold_s) {
            step_down(pace, path);
            path->changed_s = now_s;
        }
        return;
    }
    if (queue_ticks >= COOP_PACE_QUEUE_CLEAR_TICKS) {
        path->clear = false;
        return;
    }
    if (!path->clear) {
        path->clear = true;
        path->clear_since_s = now_s;
    }
    if (!at_full && now_s - path->clear_since_s >= path->clear_s && now_s - path->changed_s >= hold_s) {
        step_up(pace, path);
        path->probing = true;
        path->changed_s = path->probe_s = path->clear_since_s = now_s;
    }
}

void coop_pace_update(coop_pace_t *pace, const coop_session_stats_t *stats, double now_s) {
    if (!pace || !stats || !isfinite(now_s)) {
        return;
    }
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_pace_path_t *path = &pace->path[seat];
        if (!stats->path[seat]) {
            path->live = false;
        } else if (!path->live) {
            start(pace, path, &stats->seats[seat], now_s);
        } else {
            look(pace, path, &stats->seats[seat], now_s);
        }
    }
}

bool coop_pace_due(const coop_pace_t *pace, uint8_t seat, uint32_t tick) {
    uint32_t interval = coop_pace_interval(pace, seat);
    return tick % interval == 0;
}

uint32_t coop_pace_budget(const coop_pace_t *pace, uint8_t seat) {
    if (!pace) {
        return 0;
    }
    return seat < COOP_SEATS_MAX && pace->path[seat].live ? pace->path[seat].budget : pace->config.budget_max;
}

uint32_t coop_pace_interval(const coop_pace_t *pace, uint8_t seat) {
    return pace && seat < COOP_SEATS_MAX && pace->path[seat].live && pace->path[seat].interval > 0 ? pace->path[seat].interval : 1U;
}

void coop_pace_annotate(const coop_pace_t *pace, coop_session_stats_t *stats) {
    for (uint8_t seat = 0; pace && stats && seat < COOP_SEATS_MAX; seat++) {
        if (stats->path[seat] && pace->path[seat].live) {
            stats->seats[seat].pace_interval = pace->path[seat].interval;
            stats->seats[seat].pace_budget = pace->path[seat].budget;
        }
    }
}

uint32_t coop_pace_idle_ticks(const coop_pace_t *pace) {
    uint32_t most = 1;
    for (uint8_t seat = 0; pace && seat < COOP_SEATS_MAX; seat++) {
        uint32_t interval = coop_pace_interval(pace, seat);
        most = interval > most ? interval : most;
    }
    return most;
}
