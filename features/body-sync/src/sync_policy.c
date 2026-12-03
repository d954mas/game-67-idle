#include "sync_policy.h"

#include <math.h>

#include "features/body_sync/body_sync_types.h"
#include "sync_playback.h"

bool sync_policy_flight_returns(const sync_policy_flight_in_t *in) { return in->asleep || in->age >= SYNC_POLICY_AGE_TICKS || in->touched_body; }

float sync_policy_evidence_ticks(float round_trip_ticks, float delay_ticks, uint32_t tick_hz) {
    float ticks = round_trip_ticks + delay_ticks + 1.0f, cap = SYNC_POLICY_EVIDENCE_AGE_MAX_S * (float)tick_hz;
    return ticks < cap ? ticks : cap;
}

uint32_t sync_policy_rebind_ticks(uint32_t tick_hz) {
    return (uint32_t)ceilf(SYNC_POLICY_EVIDENCE_AGE_MAX_S * (float)tick_hz) + sync_ticks_of(SYNC_PLAYBACK_DELAY_S, tick_hz);
}

uint32_t sync_policy_agent_stride(uint32_t tick_hz, uint32_t poses) {
    float span = ceilf(SYNC_POLICY_EVIDENCE_AGE_MAX_S * (float)tick_hz) + (float)SYNC_POLICY_CHORD_TICKS_MAX;
    uint32_t stride = poses > 0 ? (uint32_t)ceilf(span / (float)poses) : 1u;
    return stride > 0 ? stride : 1u;
}

float sync_policy_box_gap(const float lo[3], const float hi[3], const float other_lo[3], const float other_hi[3]) {
    float d2 = 0.0f;
    for (int i = 0; i < 3; i++) {
        if (!isfinite(lo[i]) || !isfinite(hi[i]) || !isfinite(other_lo[i]) || !isfinite(other_hi[i])) {
            return INFINITY;
        }
        float d = other_lo[i] - hi[i] > lo[i] - other_hi[i] ? other_lo[i] - hi[i] : lo[i] - other_hi[i];
        d2 += d > 0.0f ? d * d : 0.0f;
    }
    return sqrtf(d2);
}
