#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "stand_logic.h"

/* ---- histogram ---- */

enum { BINS_PER_DECADE = 60, LOWEST_DECADE = -5 };

void stand_hist_add(stand_hist_t *hist, double value) {
    if (!isfinite(value) || value < 0.0) {
        return;
    }
    uint32_t bin = 0;
    if (value > 1e-5) {
        double index = floor((log10(value) - (double)LOWEST_DECADE) * (double)BINS_PER_DECADE) + 1.0;
        bin = index >= (double)(STAND_HIST_BINS - 1) ? STAND_HIST_BINS - 1 : (uint32_t)index;
    }
    hist->bins[bin]++;
    hist->count++;
    hist->sum += value;
    hist->max = value > hist->max ? value : hist->max;
}

/* The upper edge of the bin holding the q-th sample, capped by the largest sample seen. */
double stand_hist_quantile(const stand_hist_t *hist, double q) {
    if (hist->count == 0) {
        return 0.0;
    }
    uint64_t rank = (uint64_t)ceil(q * (double)hist->count);
    rank = rank == 0 ? 1 : rank;
    uint64_t seen = 0;
    for (uint32_t i = 0; i < STAND_HIST_BINS; i++) {
        seen += hist->bins[i];
        if (seen >= rank) {
            if (i == 0) {
                return 0.0;
            }
            double edge = pow(10.0, (double)i / (double)BINS_PER_DECADE + (double)LOWEST_DECADE);
            return edge < hist->max ? edge : hist->max;
        }
    }
    return hist->max;
}

double stand_hist_mean(const stand_hist_t *hist) { return hist->count ? hist->sum / (double)hist->count : 0.0; }

/* ---- sampling ---- */

void stand_metrics_reset(stand_metrics_t *metrics, uint32_t guests) {
    memset(metrics, 0, sizeof(*metrics));
    metrics->guests = guests > BODY_SYNC_GUESTS_MAX ? BODY_SYNC_GUESTS_MAX : guests;
}

void stand_metrics_begin_tick(stand_metrics_t *metrics) {
    for (uint32_t g = 0; g < BODY_SYNC_GUESTS_MAX; g++) {
        metrics->tick_div_max[g] = 0.0;
        metrics->tick_div_sum[g] = 0.0;
        metrics->tick_jerk_max[g] = 0.0;
        metrics->tick_div_count[g] = 0;
    }
}

void stand_metrics_divergence(stand_metrics_t *metrics, uint32_t guest, double distance_m, double rotation_deg) {
    if (guest >= metrics->guests || !isfinite(distance_m)) {
        return;
    }
    stand_hist_add(&metrics->divergence[guest], distance_m);
    metrics->tick_div_max[guest] = distance_m > metrics->tick_div_max[guest] ? distance_m : metrics->tick_div_max[guest];
    metrics->tick_div_sum[guest] += distance_m;
    metrics->tick_div_count[guest]++;
    if (isfinite(rotation_deg) && rotation_deg > metrics->rotation_max[guest]) {
        metrics->rotation_max[guest] = rotation_deg;
    }
}

void stand_metrics_jerk(stand_metrics_t *metrics, uint32_t guest, double jerk_m) {
    if (guest >= metrics->guests || !isfinite(jerk_m)) {
        return;
    }
    stand_hist_add(&metrics->jerk[guest], jerk_m);
    metrics->tick_jerk_max[guest] = jerk_m > metrics->tick_jerk_max[guest] ? jerk_m : metrics->tick_jerk_max[guest];
    if (jerk_m > (double)BODY_SYNC_JERK_OVER_M) {
        metrics->jerk_over[guest]++;
    }
}

void stand_metrics_playback(stand_metrics_t *metrics, uint32_t guest, double lag_m, double path_m, double behind_ticks, bool moved,
                            double drawn_move_m, double owner_move_m, bool offset_active) {
    if (guest >= metrics->guests || !isfinite(lag_m) || !isfinite(path_m) || !isfinite(behind_ticks)) {
        return;
    }
    stand_hist_add(&metrics->lag[guest], lag_m);
    stand_hist_add(&metrics->path[guest], path_m);
    stand_hist_add(&metrics->behind[guest], behind_ticks > 0.0 ? behind_ticks : 0.0);
    if (!moved || !isfinite(drawn_move_m) || !isfinite(owner_move_m)) {
        return;
    }
    if (drawn_move_m > 1.25 * owner_move_m + 0.01) {
        /* The render offset giving a move back is a slide by design, counted apart. */
        if (offset_active) {
            metrics->offset_steps[guest]++;
        } else {
            metrics->steps[guest]++;
        }
    }
    if (drawn_move_m > STAND_SNAP_M) {
        metrics->snaps[guest]++;
        return;
    }
    double jump = drawn_move_m - owner_move_m;
    metrics->jump_max[guest] = jump > metrics->jump_max[guest] ? jump : metrics->jump_max[guest];
}

void stand_metrics_correction(stand_metrics_t *metrics, uint32_t guest, double correction_m) {
    if (guest >= metrics->guests || !isfinite(correction_m)) {
        return;
    }
    if (correction_m > STAND_SNAP_M) {
        metrics->snaps[guest]++;
        return;
    }
    metrics->jump_max[guest] = correction_m > metrics->jump_max[guest] ? correction_m : metrics->jump_max[guest];
}

void stand_metrics_return_jump(stand_metrics_t *metrics, uint32_t guest, stand_picture_t picture, double jump_m) {
    if (guest < metrics->guests && (unsigned)picture < 3u && isfinite(jump_m)) {
        double *worst = &metrics->return_jump[guest][picture];
        *worst = jump_m > *worst ? jump_m : *worst;
        metrics->return_jumps[guest]++;
    }
}

void stand_metrics_return_unsettled(stand_metrics_t *metrics, uint32_t guest) {
    if (guest < metrics->guests) {
        metrics->return_unsettled[guest]++;
    }
}

void stand_metrics_switch_jump(stand_metrics_t *metrics, uint32_t guest, double jump_m) {
    if (guest < metrics->guests && isfinite(jump_m)) {
        metrics->switch_jump[guest] = jump_m > metrics->switch_jump[guest] ? jump_m : metrics->switch_jump[guest];
        metrics->switch_jumps[guest]++;
    }
}

void stand_metrics_aligned(stand_metrics_t *metrics, uint32_t guest, double gap_m, bool predicted) {
    if (guest < metrics->guests && isfinite(gap_m)) {
        stand_hist_add(&metrics->aligned[guest], gap_m);
        metrics->aligned_predicted[guest] += predicted ? 1u : 0u;
    }
}

void stand_metrics_pause_window(stand_metrics_t *metrics, uint32_t guest, uint32_t ticks) {
    if (guest < metrics->guests && ticks > metrics->pause_window[guest]) {
        metrics->pause_window[guest] = ticks;
    }
}

void stand_metrics_prediction(stand_metrics_t *metrics, uint32_t guest, double gap_m) {
    if (guest < metrics->guests && isfinite(gap_m)) {
        stand_hist_add(&metrics->prediction[guest], gap_m);
    }
}

void stand_metrics_flight_pause(stand_metrics_t *metrics, uint32_t guest, double gap_m) {
    if (guest < metrics->guests && isfinite(gap_m)) {
        stand_hist_add(&metrics->flight_pause[guest], gap_m);
    }
}

void stand_metrics_lost_take(stand_metrics_t *metrics, uint32_t guest, double hand_back_m) {
    if (guest < metrics->guests && isfinite(hand_back_m)) {
        metrics->lost_takes[guest]++;
        metrics->lost_take_max[guest] = hand_back_m > metrics->lost_take_max[guest] ? hand_back_m : metrics->lost_take_max[guest];
    }
}

void stand_metrics_local_correction(stand_metrics_t *metrics, uint32_t guest, double correction_m, double correction_deg) {
    if (guest < metrics->guests) {
        metrics->local_samples[guest]++;
    }
    if (guest < metrics->guests && isfinite(correction_deg) && correction_deg > metrics->local_turn_deg[guest]) {
        metrics->local_turn_deg[guest] = correction_deg;
    }
    if (guest < metrics->guests && isfinite(correction_m) && correction_m > metrics->local_correction[guest]) {
        metrics->local_correction[guest] = correction_m;
    }
}

void stand_metrics_response(stand_metrics_t *metrics, uint32_t guest, double ticks) {
    if (guest < metrics->guests && isfinite(ticks)) {
        stand_hist_add(&metrics->response[guest], ticks);
    }
}

void stand_metrics_response_miss(stand_metrics_t *metrics, uint32_t guest) {
    if (guest < metrics->guests) {
        metrics->response_misses[guest]++;
    }
}

void stand_metrics_rest(stand_metrics_t *metrics, uint32_t guest, double jitter_m, bool wake) {
    if (guest >= metrics->guests) {
        return;
    }
    metrics->rest_jitter[guest] = jitter_m > metrics->rest_jitter[guest] ? jitter_m : metrics->rest_jitter[guest];
    metrics->rest_wakes[guest] += wake ? 1u : 0u;
    metrics->rest_ticks[guest]++;
}

void stand_metrics_carry(stand_metrics_t *metrics, uint32_t guest, double gap_m) {
    if (guest >= metrics->guests) {
        return;
    }
    metrics->carry_gap[guest] = gap_m > metrics->carry_gap[guest] ? gap_m : metrics->carry_gap[guest];
    metrics->carry_ticks[guest]++;
}

void stand_metrics_join_drift(stand_metrics_t *metrics, uint32_t guest, double drift_m) {
    if (guest >= metrics->guests) {
        return;
    }
    metrics->join_drift[guest] = drift_m > metrics->join_drift[guest] ? drift_m : metrics->join_drift[guest];
    metrics->join_ticks[guest]++;
}

void stand_metrics_rest_break(stand_metrics_t *metrics, uint32_t guest, bool host) {
    if (guest < metrics->guests) {
        (host ? metrics->host_wakes : metrics->rest_breaks)[guest]++;
    }
}

void stand_metrics_creep(stand_metrics_t *metrics, uint32_t guest, double speed) {
    if (guest < metrics->guests && isfinite(speed) && speed > metrics->creep[guest]) {
        metrics->creep[guest] = speed;
    }
}

void stand_metrics_rest_lag(stand_metrics_t *metrics, uint32_t guest, uint32_t ticks) {
    if (guest < metrics->guests && ticks > metrics->rest_lag[guest]) {
        metrics->rest_lag[guest] = ticks;
    }
}

void stand_metrics_catchup(stand_metrics_t *metrics, uint32_t guest, uint32_t ticks) {
    if (guest < metrics->guests && ticks > metrics->catchup[guest]) {
        metrics->catchup[guest] = ticks;
    }
}

void stand_metrics_soft_place(stand_metrics_t *metrics, uint32_t guest, uint32_t places) {
    if (guest < metrics->guests && places > metrics->soft_places[guest]) {
        metrics->soft_places[guest] = places;
    }
}

void stand_metrics_layer_hit(stand_metrics_t *metrics, uint32_t guest, uint32_t tick, double pause_divergence) {
    if (guest >= metrics->guests) {
        return;
    }
    if (metrics->first_hit[guest] == 0u) {
        metrics->first_hit[guest] = tick + 1u;
    }
    if (isfinite(pause_divergence) && pause_divergence > metrics->pause_divergence[guest]) {
        metrics->pause_divergence[guest] = pause_divergence;
    }
}

void stand_metrics_copy_speed(stand_metrics_t *metrics, uint32_t guest, double speed) {
    if (guest < metrics->guests && isfinite(speed) && speed > metrics->copy_speed[guest]) {
        metrics->copy_speed[guest] = speed;
    }
}

void stand_metrics_end_tick(stand_metrics_t *metrics) {
    if (metrics->ticks >= BODY_SYNC_STAND_TICKS_MAX) {
        return;
    }
    uint32_t t = metrics->ticks++;
    for (uint32_t g = 0; g < metrics->guests; g++) {
        metrics->series_div_max[g][t] = (float)metrics->tick_div_max[g];
        metrics->series_div_mean[g][t] =
            metrics->tick_div_count[g] ? (float)(metrics->tick_div_sum[g] / (double)metrics->tick_div_count[g]) : 0.0f;
        metrics->series_jerk_max[g][t] = (float)metrics->tick_jerk_max[g];
    }
}

void stand_metrics_state_tick(stand_metrics_t *metrics, uint32_t guest, uint32_t tick, bool admitted) {
    uint32_t second = tick / BODY_SYNC_TICK_HZ;
    if (guest >= metrics->guests || second >= BODY_SYNC_TIME_MAX_S) {
        return;
    }
    if (metrics->state_tried_second[guest][second] < UINT16_MAX) {
        metrics->state_tried_second[guest][second]++;
    }
    if (admitted && metrics->state_ticks_second[guest][second] < UINT16_MAX) {
        metrics->state_ticks_second[guest][second]++;
    }
}

/* Whole seconds only: the run's first and last are partial. */
static void summarize_send_rate(const stand_metrics_t *m, uint32_t g, body_sync_guest_metrics_t *out) {
    uint32_t whole = m->ticks / BODY_SYNC_TICK_HZ;
    whole = whole > BODY_SYNC_TIME_MAX_S ? BODY_SYNC_TIME_MAX_S : whole;
    uint32_t lowest = BODY_SYNC_TICK_HZ, fewest_tries = BODY_SYNC_TICK_HZ;
    for (uint32_t s = 1; s < whole; s++) {
        /* A second with nothing due says nothing of the rate; one where every try was refused is
           a rate of zero. */
        uint32_t tries = m->state_tried_second[g][s];
        uint32_t n = m->state_ticks_second[g][s];
        lowest = tries > 0 && n < lowest ? n : lowest;
        fewest_tries = tries > 0 && tries < fewest_tries ? tries : fewest_tries;
    }
    out->send_rate_min = lowest;
    out->send_tries_min = fewest_tries;
    uint32_t last = whole > 0 ? m->state_ticks_second[g][whole - 1] : 0;
    out->send_shortfall_end = last < BODY_SYNC_TICK_HZ ? BODY_SYNC_TICK_HZ - last : 0;
    out->state_flooded = m->state_flooded[g];
}

void stand_metrics_bytes(stand_metrics_t *metrics, uint32_t guest, int direction, uint32_t kind, uint64_t bytes, uint32_t tick) {
    if (guest >= metrics->guests || (direction != STAND_DIR_TO_GUEST && direction != STAND_DIR_TO_HOST) || kind >= BODY_SYNC_KINDS_ALL ||
        bytes == 0) {
        return;
    }
    uint32_t second = tick / BODY_SYNC_TICK_HZ;
    second = second >= BODY_SYNC_TIME_MAX_S ? BODY_SYNC_TIME_MAX_S - 1 : second;
    uint64_t sum = metrics->bytes_second[guest][direction][kind][second] + bytes;
    metrics->bytes_second[guest][direction][kind][second] = sum > UINT32_MAX ? UINT32_MAX : (uint32_t)sum;
    metrics->bytes_total[guest][direction][kind] += bytes;
}

void stand_metrics_link(stand_metrics_t *metrics, uint32_t guest, int direction, double bytes_per_s) {
    if (guest >= metrics->guests || (direction != STAND_DIR_TO_GUEST && direction != STAND_DIR_TO_HOST) || !isfinite(bytes_per_s) ||
        bytes_per_s < 0.0) {
        return;
    }
    metrics->link_rate_sum[guest][direction] += bytes_per_s;
    metrics->link_rate_count[guest][direction]++;
}

void stand_metrics_closed(stand_metrics_t *metrics, uint8_t seat, uint32_t tick, uint32_t reason, const char *reason_name) {
    /* Both ends report one close; the first report names it. */
    for (uint32_t i = 0; i < metrics->closed_count; i++) {
        if (metrics->closed[i].seat == seat) {
            return;
        }
    }
    if (metrics->closed_count < STAND_CLOSED_MAX) {
        metrics->closed[metrics->closed_count++] = (stand_closed_t){.seat = seat, .tick = tick, .reason = reason, .reason_name = reason_name};
    }
}

static uint32_t seconds_run(const stand_metrics_t *metrics) {
    uint32_t seconds = (metrics->ticks + BODY_SYNC_TICK_HZ - 1) / BODY_SYNC_TICK_HZ;
    seconds = seconds == 0 ? 1 : seconds;
    return seconds > BODY_SYNC_TIME_MAX_S ? BODY_SYNC_TIME_MAX_S : seconds;
}

static void summarize_bytes(const stand_metrics_t *m, uint32_t g, int dir, body_sync_bytes_t *out) {
    memset(out, 0, sizeof(*out));
    double duration = (double)(m->ticks ? m->ticks : 1) / (double)BODY_SYNC_TICK_HZ;
    uint32_t seconds = seconds_run(m);
    for (uint32_t k = 0; k < BODY_SYNC_KINDS_ALL; k++) {
        out->total_bytes[k] = m->bytes_total[g][dir][k];
        out->mean_bytes_per_s[k] = (double)m->bytes_total[g][dir][k] / duration;
        uint32_t peak = 0;
        for (uint32_t s = 0; s < seconds; s++) {
            peak = m->bytes_second[g][dir][k][s] > peak ? m->bytes_second[g][dir][k][s] : peak;
        }
        out->peak_bytes_per_s[k] = (double)peak;
    }
    out->link_estimate_bytes_per_s = m->link_rate_count[g][dir] ? m->link_rate_sum[g][dir] / (double)m->link_rate_count[g][dir] : -1.0;
}

void stand_metrics_summarize(const stand_metrics_t *metrics, body_sync_report_t *report) {
    report->guest_count = metrics->guests;
    for (uint32_t g = 0; g < metrics->guests; g++) {
        body_sync_guest_metrics_t *out = &report->guests[g];
        out->seat = (uint8_t)(g + 1);
        out->divergence_max_m = metrics->divergence[g].max;
        out->divergence_p95_m = stand_hist_quantile(&metrics->divergence[g], 0.95);
        out->divergence_mean_m = stand_hist_mean(&metrics->divergence[g]);
        out->rotation_max_deg = metrics->rotation_max[g];
        out->jerk_max_m = metrics->jerk[g].max;
        out->jerk_p95_m = stand_hist_quantile(&metrics->jerk[g], 0.95);
        out->jerk_frames_over = metrics->jerk_over[g];
        out->lag_divergence_max_m = metrics->lag[g].max;
        out->lag_divergence_p95_m = stand_hist_quantile(&metrics->lag[g], 0.95);
        out->path_error_max_m = metrics->path[g].max;
        out->path_error_p95_m = stand_hist_quantile(&metrics->path[g], 0.95);
        out->step_count = metrics->steps[g];
        out->offset_step_count = metrics->offset_steps[g];
        out->behind_max_ticks = metrics->behind[g].max;
        out->behind_p95_ticks = stand_hist_quantile(&metrics->behind[g], 0.95);
        out->playback_samples = metrics->lag[g].count;
        out->response_events = (uint32_t)metrics->response[g].count;
        out->response_misses = metrics->response_misses[g];
        out->response_max_ticks = metrics->response[g].max;
        out->response_p95_ticks = stand_hist_quantile(&metrics->response[g], 0.95);
        out->rest_jitter_max_m = metrics->rest_jitter[g];
        out->rest_wakes = metrics->rest_wakes[g];
        out->rest_breaks = metrics->rest_breaks[g];
        out->host_wakes = metrics->host_wakes[g];
        out->creep_max = metrics->creep[g];
        out->carry_gap_max_m = metrics->carry_gap[g];
        out->carry_ticks = metrics->carry_ticks[g];
        out->join_drift_max_m = metrics->join_drift[g];
        out->join_ticks = metrics->join_ticks[g];
        out->rest_ticks = metrics->rest_ticks[g];
        out->rest_lag_max_ticks = metrics->rest_lag[g];
        out->soft_places_max = metrics->soft_places[g];
        out->catchup_max_ticks = metrics->catchup[g];
        out->pause_window_max_ticks = metrics->pause_window[g];
        out->aligned_predicted_samples = metrics->aligned_predicted[g];
        out->copy_speed_max = metrics->copy_speed[g];
        out->first_hit_tick = metrics->first_hit[g] ? (double)(metrics->first_hit[g] - 1u) : -1.0;
        out->pause_divergence_max_m = metrics->pause_divergence[g];
        out->snap_count = metrics->snaps[g];
        out->jump_max_m = metrics->jump_max[g];
        out->return_jump_host_m = metrics->return_jump[g][STAND_PICTURE_HOST];
        out->return_jump_own_m = metrics->return_jump[g][STAND_PICTURE_OWN];
        out->return_jump_other_m = metrics->return_jump[g][STAND_PICTURE_OTHER];
        out->return_jump_max_m = out->return_jump_host_m > out->return_jump_own_m ? out->return_jump_host_m : out->return_jump_own_m;
        out->return_jump_max_m = out->return_jump_other_m > out->return_jump_max_m ? out->return_jump_other_m : out->return_jump_max_m;
        out->return_jumps = metrics->return_jumps[g];
        out->return_unsettled = metrics->return_unsettled[g];
        out->switch_jump_max_m = metrics->switch_jump[g];
        out->switch_jumps = metrics->switch_jumps[g];
        out->aligned_samples = (uint32_t)metrics->aligned[g].count;
        out->aligned_gap_max_m = metrics->aligned[g].max;
        out->aligned_gap_p95_m = stand_hist_quantile(&metrics->aligned[g], 0.95);
        out->prediction_gap_max_m = metrics->prediction[g].max;
        out->prediction_gap_p95_m = stand_hist_quantile(&metrics->prediction[g], 0.95);
        out->flight_pause_gap_max_m = metrics->flight_pause[g].max;
        out->flight_pause_gap_p95_m = stand_hist_quantile(&metrics->flight_pause[g], 0.95);
        out->local_correction_max_m = metrics->local_correction[g];
        out->local_turn_max_deg = metrics->local_turn_deg[g];
        out->local_samples = metrics->local_samples[g];
        out->lost_takes = metrics->lost_takes[g];
        out->lost_take_max_m = metrics->lost_take_max[g];
        summarize_send_rate(metrics, g, out);
        summarize_bytes(metrics, g, STAND_DIR_TO_GUEST, &out->to_guest);
        summarize_bytes(metrics, g, STAND_DIR_TO_HOST, &out->to_host);
    }
}

/* ---- metric names ---- */

static const struct {
    const char *name;
    stand_metric_unit_t unit;
} metric_names[] = {
    {"divergence.max", STAND_UNIT_LENGTH},       {"divergence.p95", STAND_UNIT_LENGTH},        {"divergence.mean", STAND_UNIT_LENGTH},
    {"rotation.max", STAND_UNIT_ANGLE},          {"jerk.max", STAND_UNIT_LENGTH},              {"jerk.p95", STAND_UNIT_LENGTH},
    {"jerk.frames_over", STAND_UNIT_COUNT},      {"host_ticks.max", STAND_UNIT_TICKS},         {"echo_ticks.max", STAND_UNIT_TICKS},
    {"seen_ticks.max", STAND_UNIT_TICKS},        {"bytes_per_s.to_guest", STAND_UNIT_RATE},    {"bytes_per_s.to_host", STAND_UNIT_RATE},
    {"peak_bytes_per_s.to_guest", STAND_UNIT_RATE}, {"peak_bytes_per_s.to_host", STAND_UNIT_RATE},
    {"stale_ticks.max", STAND_UNIT_TICKS},       {"deferred.count", STAND_UNIT_COUNT},
    {"lag_divergence.max", STAND_UNIT_LENGTH},   {"lag_divergence.p95", STAND_UNIT_LENGTH},    {"path_error.max", STAND_UNIT_LENGTH},
    {"path_error.p95", STAND_UNIT_LENGTH},       {"jump.max", STAND_UNIT_LENGTH},              {"step.count", STAND_UNIT_COUNT},
    {"return_jump.max", STAND_UNIT_LENGTH},      {"return_jump.count", STAND_UNIT_COUNT},      {"switch_jump.max", STAND_UNIT_LENGTH},
    {"snap.count", STAND_UNIT_COUNT},         {"offset_step.count", STAND_UNIT_COUNT},     {"behind_ticks.max", STAND_UNIT_TICKS},
    {"behind_ticks.p95", STAND_UNIT_TICKS},      {"response_ticks.max", STAND_UNIT_TICKS},    {"response_ticks.p95", STAND_UNIT_TICKS},
    {"rest_jitter.max", STAND_UNIT_LENGTH},      {"rest_wakes.count", STAND_UNIT_COUNT},      {"rest_breaks.count", STAND_UNIT_COUNT},      {"host_wakes.count", STAND_UNIT_COUNT},      {"rest_lag_ticks.max", STAND_UNIT_TICKS},
    {"catchup_ticks.max", STAND_UNIT_TICKS},     {"soft_places.max", STAND_UNIT_COUNT},       {"response_misses.count", STAND_UNIT_COUNT},  {"pause_window.max", STAND_UNIT_TICKS},
    {"aligned_gap.max", STAND_UNIT_LENGTH},      {"aligned_gap.p95", STAND_UNIT_LENGTH},      {"local_correction.max", STAND_UNIT_LENGTH},
    {"local_turn.max", STAND_UNIT_ANGLE},
    {"takes.count", STAND_UNIT_COUNT},           {"take_refusals.count", STAND_UNIT_COUNT},   {"reclaims.count", STAND_UNIT_COUNT},
    {"returns.count", STAND_UNIT_COUNT},         {"takes_unended.count", STAND_UNIT_COUNT},         {"lost_takes.count", STAND_UNIT_COUNT},      {"lost_takes.max", STAND_UNIT_LENGTH},
    {"claims.count", STAND_UNIT_COUNT},          {"claims_rejected.count", STAND_UNIT_COUNT}, {"claims_format.count", STAND_UNIT_COUNT},
    {"claims_repeat.count", STAND_UNIT_COUNT},   {"claim_effects.count", STAND_UNIT_COUNT},   {"claims_overflow.count", STAND_UNIT_COUNT},
    {"claims_idle.count", STAND_UNIT_COUNT},     {"carry_gap.max", STAND_UNIT_LENGTH},       {"join_drift.max", STAND_UNIT_LENGTH},       {"claims_ended.count", STAND_UNIT_COUNT},
    {"own_ticks.max", STAND_UNIT_TICKS},         {"late_drops.count", STAND_UNIT_COUNT},
    {"cues_played.count", STAND_UNIT_COUNT},     {"cues_expected.count", STAND_UNIT_COUNT},   {"cue_echoes.count", STAND_UNIT_COUNT},
    {"cue_seen.count", STAND_UNIT_COUNT},        {"cue_refused.count", STAND_UNIT_COUNT},
    {"cues_heard.count", STAND_UNIT_COUNT},      {"cue_early.count", STAND_UNIT_COUNT},       {"cue_shed.count", STAND_UNIT_COUNT},
    {"cue_lead_ticks.max", STAND_UNIT_TICKS},    {"cue_late_ticks.max", STAND_UNIT_TICKS},    {"cue_capped.count", STAND_UNIT_COUNT},    {"claim_timeouts.count", STAND_UNIT_COUNT},
    {"cue_implausible.count", STAND_UNIT_COUNT},
    {"send_rate.min", STAND_UNIT_COUNT},         {"send_tries.min", STAND_UNIT_COUNT},         {"send_shortfall.end", STAND_UNIT_COUNT},
};

bool stand_metric_unit(const char *name, stand_metric_unit_t *unit) {
    for (size_t i = 0; i < sizeof(metric_names) / sizeof(metric_names[0]); i++) {
        if (strcmp(name, metric_names[i].name) == 0) {
            *unit = metric_names[i].unit;
            return true;
        }
    }
    return false;
}

static double peak_total(const stand_metrics_t *m, uint32_t g, int dir) {
    uint32_t seconds = seconds_run(m);
    double peak = 0.0;
    for (uint32_t s = 0; s < seconds; s++) {
        double sum = 0.0;
        for (uint32_t k = 0; k < BODY_SYNC_KINDS_ALL; k++) {
            sum += (double)m->bytes_second[g][dir][k][s];
        }
        peak = sum > peak ? sum : peak;
    }
    return peak;
}

/* A throw by `seat`'s player that ended done. */
static bool threw(const body_sync_report_t *report, uint8_t seat) {
    for (uint32_t i = 0; i < report->action_count; i++) {
        const body_sync_action_metrics_t *a = &report->actions[i];
        if (a->player == seat && a->start_tick != UINT32_MAX && a->verb == BODY_SYNC_VERB_THROW && a->outcome == BODY_SYNC_OUTCOME_DONE) {
            return true;
        }
    }
    return false;
}

bool stand_metric_value(const body_sync_report_t *report, const stand_metrics_t *metrics, const char *name, double *value, char *detail,
                        size_t detail_size) {
    if (detail && detail_size) {
        detail[0] = '\0';
    }
    stand_metric_unit_t unit;
    if (!stand_metric_unit(name, &unit)) {
        return false;
    }
    double worst = 0.0;
    if (strncmp(name, "host_ticks", 10) == 0 || strncmp(name, "echo_ticks", 10) == 0 || strncmp(name, "seen_ticks", 10) == 0) {
        for (uint32_t i = 0; i < report->action_count; i++) {
            const body_sync_action_metrics_t *a = &report->actions[i];
            bool counts = a->start_tick != UINT32_MAX && (name[0] == 'e' ? a->answered : a->shows);
            if (!counts) {
                continue;
            }
            int32_t v = name[0] == 'h' ? a->host_ticks : name[0] == 'e' ? a->echo_ticks : a->seen_ticks;
            if (v < 0) {
                /* Never seen is no delay of zero: the bound cannot hold. */
                if (detail && detail_size) {
                    snprintf(detail, detail_size, "%s on line %u was never seen", a->label[0] ? a->label : stand_verb_name(a->verb), a->line);
                }
                *value = (double)INFINITY;
                return true;
            }
            worst = (double)v > worst ? (double)v : worst;
        }
        *value = worst;
        return true;
    }
    if (strcmp(name, "own_ticks.max") == 0) {
        uint32_t owns = 0;
        const body_sync_action_metrics_t *slowest = NULL;
        for (uint32_t i = 0; i < report->action_count; i++) {
            const body_sync_action_metrics_t *a = &report->actions[i];
            if (a->start_tick == UINT32_MAX || !a->own) {
                continue;
            }
            owns++;
            if (a->own_ticks < 0) {
                if (detail && detail_size) {
                    snprintf(detail, detail_size, "%s on line %u never showed on its actor", a->label[0] ? a->label : stand_verb_name(a->verb), a->line);
                }
                *value = (double)INFINITY;
                return true;
            }
            if (!slowest || a->own_ticks > slowest->own_ticks) {
                slowest = a;
            }
        }
        if (owns == 0 && detail && detail_size) {
            snprintf(detail, detail_size, "no own action was measured");
        } else if (slowest && detail && detail_size) {
            snprintf(detail, detail_size, "%s on line %u", slowest->label[0] ? slowest->label : stand_verb_name(slowest->verb), slowest->line);
        }
        *value = owns == 0 ? (double)INFINITY : (double)slowest->own_ticks;
        return true;
    }
    if (strcmp(name, "cues_heard.count") == 0) {
        /* A floor: the guest that heard fewest. */
        double fewest = report->guest_count > 0 ? (double)INFINITY : 0.0;
        for (uint32_t g = 0; g < report->guest_count; g++) {
            fewest = (double)report->guests[g].cues_heard < fewest ? (double)report->guests[g].cues_heard : fewest;
        }
        *value = fewest;
        return true;
    }
    if (strcmp(name, "join_drift.max") == 0) {
        /* Only a guest that joined late with a body held measures one; none at all fails. */
        uint32_t ticks = 0;
        double drift = 0.0;
        for (uint32_t g = 0; g < report->guest_count; g++) {
            ticks += report->guests[g].join_ticks;
            drift = report->guests[g].join_ticks > 0 && report->guests[g].join_drift_max_m > drift ? report->guests[g].join_drift_max_m : drift;
        }
        if (ticks == 0 && detail && detail_size) {
            snprintf(detail, detail_size, "no late join with a held body was measured");
        }
        *value = ticks == 0 ? (double)INFINITY : drift;
        return true;
    }
    /* Across guests a bound reads the worst guest: the highest of a maximum, the lowest of a
       minimum. */
    const size_t length = strlen(name);
    const bool minimum = length > 4 && strcmp(name + length - 4, ".min") == 0;
    worst = minimum && report->guest_count > 0 ? (double)INFINITY : 0.0;
    for (uint32_t g = 0; g < report->guest_count; g++) {
        const body_sync_guest_metrics_t *m = &report->guests[g];
        double v = 0.0;
        if (strcmp(name, "divergence.max") == 0) {
            v = m->divergence_max_m;
        } else if (strcmp(name, "divergence.p95") == 0) {
            v = m->divergence_p95_m;
        } else if (strcmp(name, "divergence.mean") == 0) {
            v = m->divergence_mean_m;
        } else if (strcmp(name, "rotation.max") == 0) {
            v = m->rotation_max_deg;
        } else if (strcmp(name, "jerk.max") == 0) {
            v = m->jerk_max_m;
        } else if (strcmp(name, "jerk.p95") == 0) {
            v = m->jerk_p95_m;
        } else if (strcmp(name, "jerk.frames_over") == 0) {
            v = (double)m->jerk_frames_over;
        } else if (strcmp(name, "stale_ticks.max") == 0) {
            v = (double)m->stale_max_ticks;
        } else if (strcmp(name, "deferred.count") == 0) {
            v = (double)m->deferred;
        } else if (m->playback_samples == 0 && (strncmp(name, "lag_divergence", 14) == 0 || strncmp(name, "path_error", 10) == 0 ||
                                                strcmp(name, "jump.max") == 0 || strcmp(name, "step.count") == 0 || strcmp(name, "snap.count") == 0 ||
                                                strcmp(name, "offset_step.count") == 0 || strncmp(name, "behind_ticks", 12) == 0)) {
            /* No copy measured is no evidence: the bound cannot hold. */
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u: no copy was measured", (unsigned)m->seat);
            }
            *value = (double)INFINITY;
            return true;
        } else if (m->rest_ticks == 0 && (strcmp(name, "rest_jitter.max") == 0 || strcmp(name, "rest_wakes.count") == 0)) {
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u: no rest was measured", (unsigned)m->seat);
            }
            *value = (double)INFINITY;
            return true;
        } else if (m->carry_ticks == 0 && strcmp(name, "carry_gap.max") == 0) {
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u: no carry was measured", (unsigned)m->seat);
            }
            *value = (double)INFINITY;
            return true;
        } else if (strcmp(name, "carry_gap.max") == 0) {
            v = m->carry_gap_max_m;

        } else if (m->response_events == 0 && strncmp(name, "response_ticks", 14) == 0) {
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u: no hit was measured", (unsigned)m->seat);
            }
            *value = (double)INFINITY;
            return true;
        } else if (strcmp(name, "response_ticks.max") == 0) {
            v = m->response_max_ticks;
        } else if (strcmp(name, "response_ticks.p95") == 0) {
            v = m->response_p95_ticks;
        } else if (strcmp(name, "rest_jitter.max") == 0) {
            v = m->rest_jitter_max_m;
        } else if (strcmp(name, "rest_wakes.count") == 0) {
            v = (double)m->rest_wakes;
        } else if (strcmp(name, "rest_breaks.count") == 0) {
            v = (double)m->rest_breaks;
        } else if (strcmp(name, "host_wakes.count") == 0) {
            v = (double)m->host_wakes;
        } else if (strcmp(name, "rest_lag_ticks.max") == 0) {
            v = (double)m->rest_lag_max_ticks;
        } else if (strcmp(name, "soft_places.max") == 0) {
            v = (double)m->soft_places_max;
        } else if (strcmp(name, "catchup_ticks.max") == 0) {
            v = (double)m->catchup_max_ticks;
        } else if (strcmp(name, "pause_window.max") == 0) {
            v = (double)m->pause_window_max_ticks;
        } else if (strcmp(name, "response_misses.count") == 0) {
            v = (double)m->response_misses;
        } else if (strcmp(name, "behind_ticks.max") == 0) {
            v = m->behind_max_ticks;
        } else if (strcmp(name, "behind_ticks.p95") == 0) {
            v = m->behind_p95_ticks;
        } else if (strcmp(name, "offset_step.count") == 0) {
            v = (double)m->offset_step_count;
        } else if (strcmp(name, "lag_divergence.max") == 0) {
            v = m->lag_divergence_max_m;
        } else if (strcmp(name, "lag_divergence.p95") == 0) {
            v = m->lag_divergence_p95_m;
        } else if (strcmp(name, "path_error.max") == 0) {
            v = m->path_error_max_m;
        } else if (strcmp(name, "path_error.p95") == 0) {
            v = m->path_error_p95_m;
        } else if (strcmp(name, "jump.max") == 0) {
            v = m->jump_max_m;
        } else if (strcmp(name, "return_jump.count") == 0) {
            v = (double)m->return_jumps;
        } else if (strcmp(name, "return_jump.max") == 0 && m->return_unsettled > 0) {
            /* A window cut short may have closed before the jump showed. */
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u: %u return windows closed before their picture played the host", (unsigned)m->seat,
                         (unsigned)m->return_unsettled);
            }
            *value = (double)INFINITY;
            return true;
        } else if ((strcmp(name, "return_jump.max") == 0 && m->return_jumps == 0) || (strcmp(name, "switch_jump.max") == 0 && m->switch_jumps == 0)) {
            /* No handover measured is no evidence of a smooth one. */
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u: no %s was measured", (unsigned)m->seat, name[0] == 'r' ? "return" : "switch");
            }
            *value = (double)INFINITY;
            return true;
        } else if (strcmp(name, "return_jump.max") == 0) {
            v = m->return_jump_max_m;
        } else if (strcmp(name, "switch_jump.max") == 0) {
            v = m->switch_jump_max_m;
        } else if (strncmp(name, "aligned_gap", 11) == 0 && m->aligned_samples == 0) {
            if (detail && detail_size) {
                snprintf(detail, detail_size, "no aligned sample was measured");
            }
            v = (double)INFINITY;
        } else if (strcmp(name, "aligned_gap.max") == 0) {
            v = m->aligned_gap_max_m;
        } else if (strcmp(name, "aligned_gap.p95") == 0) {
            v = m->aligned_gap_p95_m;
        } else if ((strcmp(name, "local_correction.max") == 0 || strcmp(name, "local_turn.max") == 0) && m->local_samples == 0 &&
                   threw(report, m->seat)) {
            /* A thrower simulates what it throws: none measured is no evidence of no correction. */
            if (detail && detail_size) {
                snprintf(detail, detail_size, "g%u threw but no body it simulates was measured", (unsigned)m->seat);
            }
            *value = (double)INFINITY;
            return true;
        } else if (strcmp(name, "local_correction.max") == 0) {
            v = m->local_correction_max_m;
        } else if (strcmp(name, "local_turn.max") == 0) {
            v = m->local_turn_max_deg;
        } else if (strcmp(name, "takes.count") == 0) {
            v = (double)m->takes;
        } else if (strcmp(name, "take_refusals.count") == 0) {
            v = (double)m->take_refusals;
        } else if (strcmp(name, "reclaims.count") == 0) {
            v = (double)m->reclaims;
        } else if (strcmp(name, "returns.count") == 0) {
            v = (double)m->returns;
        } else if (strcmp(name, "takes_unended.count") == 0) {
            v = (double)m->takes_unended;
        } else if (strcmp(name, "lost_takes.count") == 0) {
            v = (double)m->lost_takes;
        } else if (strcmp(name, "lost_takes.max") == 0) {
            v = m->lost_take_max_m;
        } else if (strcmp(name, "claims.count") == 0) {
            v = (double)m->claims;
        } else if (strcmp(name, "claims_rejected.count") == 0) {
            v = (double)m->claims_rejected;
        } else if (strcmp(name, "claims_format.count") == 0) {
            v = (double)m->claims_format;
        } else if (strcmp(name, "claims_repeat.count") == 0) {
            v = (double)m->claims_repeat;
        } else if (strcmp(name, "claim_effects.count") == 0) {
            v = (double)m->claim_effects;
        } else if (strcmp(name, "claims_overflow.count") == 0) {
            v = (double)m->claims_overflow;
        } else if (strcmp(name, "claims_idle.count") == 0) {
            v = (double)m->claims_idle;
        } else if (strcmp(name, "claims_ended.count") == 0) {
            v = (double)m->claims_ended;
        } else if (strcmp(name, "cues_played.count") == 0) {
            v = (double)m->cues_played;
        } else if (strcmp(name, "cues_expected.count") == 0) {
            v = (double)m->cues_expected;
        } else if (strcmp(name, "cue_echoes.count") == 0) {
            v = (double)m->cue_echoes;
        } else if (strcmp(name, "cue_seen.count") == 0) {
            v = (double)m->cue_seen;
        } else if (strcmp(name, "cue_refused.count") == 0) {
            v = (double)m->cue_refused;
        } else if (strcmp(name, "cue_early.count") == 0) {
            v = (double)m->cue_early;
        } else if (strcmp(name, "cue_shed.count") == 0) {
            v = (double)m->cue_shed;
        } else if (strcmp(name, "cue_lead_ticks.max") == 0) {
            v = m->cue_lead_ticks_max;
        } else if (strcmp(name, "cue_late_ticks.max") == 0) {
            v = m->cue_late_ticks_max;
        } else if (strcmp(name, "claim_timeouts.count") == 0) {
            v = (double)m->claim_timeouts;
        } else if (strcmp(name, "cue_capped.count") == 0) {
            v = (double)m->cue_capped;
        } else if (strcmp(name, "cue_implausible.count") == 0) {
            v = (double)m->cue_implausible;
        } else if (strcmp(name, "send_rate.min") == 0) {
            v = (double)m->send_rate_min;
        } else if (strcmp(name, "send_tries.min") == 0) {
            v = (double)m->send_tries_min;
        } else if (strcmp(name, "send_shortfall.end") == 0) {
            v = (double)m->send_shortfall_end;
        } else if (strcmp(name, "late_drops.count") == 0) {
            v = (double)m->late_drops;
        } else if (strcmp(name, "step.count") == 0) {
            v = (double)m->step_count;
        } else if (strcmp(name, "snap.count") == 0) {
            v = (double)m->snap_count;
        } else if (strncmp(name, "bytes_per_s.", 12) == 0) {
            const body_sync_bytes_t *b = strcmp(name + 12, "to_guest") == 0 ? &m->to_guest : &m->to_host;
            for (uint32_t k = 0; k < BODY_SYNC_KINDS_ALL; k++) {
                v += b->mean_bytes_per_s[k];
            }
        } else if (metrics) {
            v = peak_total(metrics, g, strcmp(name + 17, "to_guest") == 0 ? STAND_DIR_TO_GUEST : STAND_DIR_TO_HOST);
        }
        worst = minimum ? (v < worst ? v : worst) : (v > worst ? v : worst);
    }
    *value = worst;
    return true;
}

/* ---- JSON ---- */

typedef struct json {
    char *buffer;
    size_t capacity;
    size_t length; /* counts past the capacity, so a short buffer learns the size it needs */
    bool broken;   /* a formatted piece did not fit its scratch: the text would not be JSON */
} json_t;

static void raw(json_t *j, const char *text, size_t n) {
    if (j->length + n < j->capacity) {
        memcpy(j->buffer + j->length, text, n);
    }
    j->length += n;
}

static void put(json_t *j, const char *text) { raw(j, text, strlen(text)); }

__attribute__((format(printf, 2, 3))) static void putf(json_t *j, const char *format, ...) {
    char temp[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(temp, sizeof(temp), format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= sizeof(temp)) {
        j->broken = true;
        return;
    }
    raw(j, temp, (size_t)n);
}

static void number(json_t *j, double v) {
    if (!isfinite(v)) {
        put(j, "null");
    } else {
        putf(j, "%.6g", v);
    }
}

static void string(json_t *j, const char *s) {
    put(j, "\"");
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            char e[2] = {'\\', (char)c};
            raw(j, e, 2);
        } else if (c < 0x20 || c > 0x7E) {
            putf(j, "\\u%04x", (unsigned)c);
        } else {
            raw(j, (const char *)&c, 1);
        }
    }
    put(j, "\"");
}

static void key(json_t *j, const char *k) {
    string(j, k);
    put(j, ":");
}

static const char *kind_name(uint32_t kind) {
    static const char *seam[] = {"header", "copy", "sim", "held", "authority"};
    return kind < BODY_SYNC_SEAM_KINDS ? seam[kind] : body_sync_stand_kind_name((body_sync_stand_kind_t)(kind - BODY_SYNC_SEAM_KINDS));
}

static void bytes_object(json_t *j, const body_sync_bytes_t *b) {
    put(j, "{");
    key(j, "link_estimate_bytes_per_s");
    number(j, b->link_estimate_bytes_per_s);
    put(j, ",");
    key(j, "kinds");
    put(j, "{");
    for (uint32_t k = 0; k < BODY_SYNC_KINDS_ALL; k++) {
        if (k) {
            put(j, ",");
        }
        key(j, kind_name(k));
        put(j, "{");
        key(j, "mean");
        number(j, b->mean_bytes_per_s[k]);
        put(j, ",");
        key(j, "peak");
        number(j, b->peak_bytes_per_s[k]);
        put(j, ",");
        key(j, "total");
        putf(j, "%llu", (unsigned long long)b->total_bytes[k]);
        put(j, "}");
    }
    put(j, "}}");
}

static void float_series(json_t *j, const float *values, uint32_t count) {
    put(j, "[");
    for (uint32_t i = 0; i < count; i++) {
        if (i) {
            put(j, ",");
        }
        if (!isfinite(values[i])) {
            put(j, "null");
        } else {
            putf(j, "%.4g", (double)values[i]);
        }
    }
    put(j, "]");
}

static void series(json_t *j, const stand_metrics_t *m, uint32_t g) {
    put(j, ",");
    key(j, "series");
    put(j, "{");
    key(j, "divergence_max");
    float_series(j, m->series_div_max[g], m->ticks);
    put(j, ",");
    key(j, "divergence_mean");
    float_series(j, m->series_div_mean[g], m->ticks);
    put(j, ",");
    key(j, "jerk_max");
    float_series(j, m->series_jerk_max[g], m->ticks);
    put(j, ",");
    key(j, "bytes_per_s");
    put(j, "{");
    uint32_t seconds = seconds_run(m);
    for (int dir = 0; dir < 2; dir++) {
        if (dir) {
            put(j, ",");
        }
        key(j, dir == STAND_DIR_TO_GUEST ? "to_guest" : "to_host");
        put(j, "{");
        for (uint32_t k = 0; k < BODY_SYNC_KINDS_ALL; k++) {
            if (k) {
                put(j, ",");
            }
            key(j, kind_name(k));
            put(j, "[");
            for (uint32_t s = 0; s < seconds; s++) {
                putf(j, s ? ",%u" : "%u", m->bytes_second[g][dir][k][s]);
            }
            put(j, "]");
        }
        put(j, "}");
    }
    put(j, "}}");
}

bool stand_json_write(const body_sync_report_t *r, const stand_metrics_t *m, bool with_series, char *buffer, size_t capacity, size_t *size) {
    json_t j = {.buffer = buffer, .capacity = buffer ? capacity : 0, .length = 0};
    put(&j, "{");
    key(&j, "schema");
    string(&j, BODY_SYNC_METRICS_SCHEMA);
    put(&j, ",");
    key(&j, "scenario");
    string(&j, r->scenario);
    put(&j, ",");
    key(&j, "scene");
    string(&j, r->scene);
    put(&j, ",");
    key(&j, "implementation");
    string(&j, r->implementation);
    put(&j, ",");
    key(&j, "seed");
    putf(&j, "%llu", (unsigned long long)r->seed);
    put(&j, ",");
    key(&j, "tick_hz");
    putf(&j, "%u", r->tick_hz);
    put(&j, ",");
    key(&j, "light_mass_max");
    number(&j, (double)r->light_mass_max);
    put(&j, ",");
    key(&j, "authority");
    put(&j, r->authority == BODY_SYNC_AUTHORITY_INTERACTION ? "\"interaction\"" : "\"host\"");
    put(&j, ",");
    key(&j, "ticks");
    putf(&j, "%u", r->ticks);
    put(&j, ",");
    key(&j, "rest_tick");
    if (r->rest_tick == UINT32_MAX) {
        put(&j, "null");
    } else {
        putf(&j, "%u", r->rest_tick);
    }
    put(&j, ",");
    key(&j, "passed");
    put(&j, r->passed ? "true" : "false");
    put(&j, ",");
    key(&j, "guests");
    put(&j, "[");
    for (uint32_t g = 0; g < r->guest_count; g++) {
        const body_sync_guest_metrics_t *gm = &r->guests[g];
        put(&j, g ? ",{" : "{");
        key(&j, "seat");
        putf(&j, "%u", (unsigned)gm->seat);
        put(&j, ",");
        key(&j, "divergence");
        put(&j, "{\"unit\":\"m\",\"includes_copy_latency\":true,");
        key(&j, "max");
        number(&j, gm->divergence_max_m);
        put(&j, ",");
        key(&j, "p95");
        number(&j, gm->divergence_p95_m);
        put(&j, ",");
        key(&j, "mean");
        number(&j, gm->divergence_mean_m);
        put(&j, ",");
        key(&j, "rotation_max_deg");
        number(&j, gm->rotation_max_deg);
        put(&j, "},");
        key(&j, "jerk");
        put(&j, "{\"unit\":\"m\",");
        key(&j, "max");
        number(&j, gm->jerk_max_m);
        put(&j, ",");
        key(&j, "p95");
        number(&j, gm->jerk_p95_m);
        put(&j, ",");
        key(&j, "frames_over");
        putf(&j, "%u", gm->jerk_frames_over);
        put(&j, ",");
        key(&j, "over_m");
        number(&j, (double)BODY_SYNC_JERK_OVER_M);
        put(&j, "},");
        key(&j, "playback");
        put(&j, "{\"unit\":\"m\",");
        key(&j, "lag_divergence_max");
        number(&j, gm->lag_divergence_max_m);
        put(&j, ",");
        key(&j, "lag_divergence_p95");
        number(&j, gm->lag_divergence_p95_m);
        put(&j, ",");
        key(&j, "path_error_max");
        number(&j, gm->path_error_max_m);
        put(&j, ",");
        key(&j, "path_error_p95");
        number(&j, gm->path_error_p95_m);
        put(&j, ",");
        key(&j, "jump_max");
        number(&j, gm->jump_max_m);
        put(&j, ",");
        key(&j, "return_jump_max");
        number(&j, gm->return_jump_max_m);
        put(&j, ",");
        key(&j, "return_jump_host");
        number(&j, gm->return_jump_host_m);
        put(&j, ",");
        key(&j, "return_jump_own");
        number(&j, gm->return_jump_own_m);
        put(&j, ",");
        key(&j, "return_jump_other");
        number(&j, gm->return_jump_other_m);
        put(&j, ",");
        key(&j, "return_jumps");
        putf(&j, "%u", gm->return_jumps);
        put(&j, ",");
        key(&j, "return_unsettled");
        putf(&j, "%u", gm->return_unsettled);
        put(&j, ",");
        key(&j, "switch_jump_max");
        number(&j, gm->switch_jump_max_m);
        put(&j, ",");
        key(&j, "switch_jumps");
        putf(&j, "%u", gm->switch_jumps);
        put(&j, ",");
        key(&j, "aligned_gap_max");
        number(&j, gm->aligned_gap_max_m);
        put(&j, ",");
        key(&j, "aligned_gap_p95");
        number(&j, gm->aligned_gap_p95_m);
        put(&j, ",");
        key(&j, "aligned_samples");
        putf(&j, "%u", gm->aligned_samples);
        put(&j, ",");
        key(&j, "prediction_gap_max");
        number(&j, gm->prediction_gap_max_m);
        put(&j, ",");
        key(&j, "prediction_gap_p95");
        number(&j, gm->prediction_gap_p95_m);
        put(&j, ",");
        key(&j, "flight_pause_gap_max");
        number(&j, gm->flight_pause_gap_max_m);
        put(&j, ",");
        key(&j, "flight_pause_gap_p95");
        number(&j, gm->flight_pause_gap_p95_m);
        put(&j, ",");
        key(&j, "local_correction_max");
        number(&j, gm->local_correction_max_m);
        put(&j, ",");
        key(&j, "local_turn_max");
        number(&j, gm->local_turn_max_deg);
        put(&j, ",");
        key(&j, "local_samples");
        putf(&j, "%u", gm->local_samples);
        put(&j, ",");
        key(&j, "takes");
        putf(&j, "%u", gm->takes);
        put(&j, ",");
        key(&j, "take_refusals");
        putf(&j, "%u", gm->take_refusals);
        put(&j, ",");
        key(&j, "reclaims");
        putf(&j, "%u", gm->reclaims);
        put(&j, ",");
        key(&j, "returns");
        putf(&j, "%u", gm->returns);
        put(&j, ",");
        key(&j, "takes_unended");
        putf(&j, "%u", gm->takes_unended);
        put(&j, ",");
        key(&j, "lost_takes");
        putf(&j, "%u", gm->lost_takes);
        put(&j, ",");
        key(&j, "lost_takes_max");
        number(&j, gm->lost_take_max_m);
        put(&j, ",");
        key(&j, "claims");
        putf(&j, "%u", gm->claims);
        put(&j, ",");
        key(&j, "claims_rejected");
        putf(&j, "%u", gm->claims_rejected);
        put(&j, ",");
        key(&j, "claims_format");
        putf(&j, "%u", gm->claims_format);
        put(&j, ",");
        key(&j, "claims_repeat");
        putf(&j, "%u", gm->claims_repeat);
        put(&j, ",");
        key(&j, "claim_effects");
        putf(&j, "%u", gm->claim_effects);
        put(&j, ",");
        key(&j, "cues_played");
        putf(&j, "%u", gm->cues_played);
        put(&j, ",");
        key(&j, "cues_expected");
        putf(&j, "%u", gm->cues_expected);
        put(&j, ",");
        key(&j, "cue_echoes");
        putf(&j, "%u", gm->cue_echoes);
        put(&j, ",");
        key(&j, "cue_seen");
        putf(&j, "%u", gm->cue_seen);
        put(&j, ",");
        key(&j, "cue_refused");
        putf(&j, "%u", gm->cue_refused);
        put(&j, ",");
        key(&j, "cues_heard");
        putf(&j, "%u", gm->cues_heard);
        put(&j, ",");
        key(&j, "cue_early");
        putf(&j, "%u", gm->cue_early);
        put(&j, ",");
        key(&j, "cue_shed");
        putf(&j, "%u", gm->cue_shed);
        put(&j, ",");
        key(&j, "cue_lead_ticks_max");
        number(&j, gm->cue_lead_ticks_max);
        put(&j, ",");
        key(&j, "cue_late_ticks_max");
        number(&j, gm->cue_late_ticks_max);
        put(&j, ",");
        key(&j, "claim_timeouts");
        putf(&j, "%u", gm->claim_timeouts);
        put(&j, ",");
        key(&j, "cue_capped");
        putf(&j, "%u", gm->cue_capped);
        put(&j, ",");
        key(&j, "cue_implausible");
        putf(&j, "%u", gm->cue_implausible);
        put(&j, ",");
        key(&j, "claims_ended");
        putf(&j, "%u", gm->claims_ended);
        put(&j, ",");
        key(&j, "claims_overflow");
        putf(&j, "%u", gm->claims_overflow);
        put(&j, ",");
        key(&j, "claims_idle");
        putf(&j, "%u", gm->claims_idle);
        put(&j, ",");
        key(&j, "steps");
        putf(&j, "%u", gm->step_count);
        put(&j, ",");
        key(&j, "snaps");
        putf(&j, "%u", gm->snap_count);
        put(&j, ",");
        key(&j, "offset_steps");
        putf(&j, "%u", gm->offset_step_count);
        put(&j, ",");
        key(&j, "catchup_ticks_max");
        putf(&j, "%u", gm->catchup_max_ticks);
        put(&j, ",");
        key(&j, "behind_ticks_max");
        number(&j, gm->behind_max_ticks);
        put(&j, ",");
        key(&j, "behind_ticks_p95");
        number(&j, gm->behind_p95_ticks);
        put(&j, ",");
        key(&j, "samples");
        putf(&j, "%llu", (unsigned long long)gm->playback_samples);
        put(&j, "},");
        key(&j, "layer");
        put(&j, "{");
        key(&j, "response_events");
        putf(&j, "%u", gm->response_events);
        put(&j, ",");
        key(&j, "response_misses");
        putf(&j, "%u", gm->response_misses);
        put(&j, ",");
        key(&j, "response_ticks_max");
        number(&j, gm->response_max_ticks);
        put(&j, ",");
        key(&j, "response_ticks_p95");
        number(&j, gm->response_p95_ticks);
        put(&j, ",");
        key(&j, "rest_jitter_max");
        number(&j, gm->rest_jitter_max_m);
        put(&j, ",");
        key(&j, "rest_wakes");
        putf(&j, "%u", gm->rest_wakes);
        put(&j, ",");
        key(&j, "rest_breaks");
        putf(&j, "%u", gm->rest_breaks);
        put(&j, ",");
        key(&j, "host_wakes");
        putf(&j, "%u", gm->host_wakes);
        put(&j, ",");
        key(&j, "creep_max");
        number(&j, gm->creep_max);
        put(&j, ",");
        key(&j, "carry_gap_max");
        number(&j, gm->carry_gap_max_m);
        put(&j, ",");
        key(&j, "join_drift_max");
        number(&j, gm->join_drift_max_m);
        put(&j, ",");
        key(&j, "join_ticks");
        putf(&j, "%u", gm->join_ticks);
        put(&j, ",");
        key(&j, "rest_ticks");
        putf(&j, "%u", gm->rest_ticks);
        put(&j, ",");
        key(&j, "rest_lag_ticks_max");
        putf(&j, "%u", gm->rest_lag_max_ticks);
        put(&j, ",");
        key(&j, "soft_places_max");
        putf(&j, "%u", gm->soft_places_max);
        put(&j, ",");
        key(&j, "pause_window_max_ticks");
        putf(&j, "%u", gm->pause_window_max_ticks);
        put(&j, ",");
        key(&j, "aligned_predicted_samples");
        putf(&j, "%u", gm->aligned_predicted_samples);
        put(&j, ",");
        key(&j, "copy_speed_max");
        number(&j, gm->copy_speed_max);
        put(&j, ",");
        key(&j, "first_hit_tick");
        number(&j, gm->first_hit_tick);
        put(&j, ",");
        key(&j, "pause_divergence_max");
        number(&j, gm->pause_divergence_max_m);
        put(&j, "},");
        key(&j, "to_guest");
        bytes_object(&j, &gm->to_guest);
        put(&j, ",");
        key(&j, "to_host");
        bytes_object(&j, &gm->to_host);
        put(&j, ",");
        key(&j, "link");
        put(&j, "{");
        key(&j, "rtt_ms");
        number(&j, gm->rtt_ms);
        put(&j, ",");
        key(&j, "loss");
        number(&j, gm->loss);
        put(&j, "},");
        key(&j, "seam");
        putf(&j, "{\"refused\":%u,\"stale\":%u,\"rejected\":%u,\"late_drops\":%u,\"deferred\":%llu,\"stale_max_ticks\":%u,"
                 "\"flush_over_limit\":%u,\"packets_to_guest\":%u}",
             gm->refused, gm->stale, gm->rejected, gm->late_drops, (unsigned long long)gm->deferred, gm->stale_max_ticks,
             gm->flush_over_limit, gm->packets_to_guest);
        if (with_series && m) {
            series(&j, m, g);
        }
        put(&j, "}");
    }
    put(&j, "],");
    key(&j, "actions");
    put(&j, "[");
    for (uint32_t i = 0; i < r->action_count; i++) {
        const body_sync_action_metrics_t *a = &r->actions[i];
        put(&j, i ? ",{" : "{");
        putf(&j, "\"line\":%u,", a->line);
        key(&j, "label");
        string(&j, a->label);
        putf(&j, ",\"player\":%u,", (unsigned)a->player);
        key(&j, "verb");
        string(&j, stand_verb_name(a->verb));
        put(&j, ",");
        key(&j, "start_tick");
        if (a->start_tick == UINT32_MAX) {
            put(&j, "null");
        } else {
            putf(&j, "%u", a->start_tick);
        }
        put(&j, ",");
        key(&j, "outcome");
        string(&j, body_sync_outcome_name(a->outcome));
        putf(&j, ",\"host_ticks\":%d,\"echo_ticks\":%d,\"seen_ticks\":%d,\"own\":%s,\"own_wall\":%s,\"own_ticks\":%d,\"shows\":%s,\"answered\":%s}",
             a->host_ticks, a->echo_ticks, a->seen_ticks, a->own ? "true" : "false", a->own_wall ? "true" : "false", a->own_ticks, a->shows ? "true" : "false", a->answered ? "true" : "false");
    }
    put(&j, "],");
    key(&j, "checks");
    put(&j, "[");
    for (uint32_t i = 0; i < r->check_count; i++) {
        const body_sync_check_metrics_t *c = &r->checks[i];
        put(&j, i ? ",{" : "{");
        putf(&j, "\"line\":%u,", c->line);
        key(&j, "kind");
        string(&j, stand_expect_name(c->kind));
        put(&j, ",");
        key(&j, "passed");
        put(&j, c->passed ? "true" : "false");
        put(&j, ",");
        key(&j, "value");
        number(&j, c->value);
        put(&j, ",");
        key(&j, "limit");
        number(&j, c->limit);
        put(&j, ",");
        key(&j, "detail");
        string(&j, c->detail);
        put(&j, "}");
    }
    put(&j, "],");
    key(&j, "sessions_closed");
    put(&j, "[");
    for (uint32_t i = 0; m && i < m->closed_count; i++) {
        putf(&j, "%s{\"seat\":%u,\"tick\":%u,\"reason\":%u,", i ? "," : "", (unsigned)m->closed[i].seat, m->closed[i].tick, m->closed[i].reason);
        key(&j, "reason_name");
        string(&j, m->closed[i].reason_name ? m->closed[i].reason_name : "");
        put(&j, "}");
    }
    put(&j, "]}\n");
    if (size) {
        *size = j.length;
    }
    if (buffer && j.length < capacity && !j.broken) {
        buffer[j.length] = '\0';
        return true;
    }
    return false;
}
