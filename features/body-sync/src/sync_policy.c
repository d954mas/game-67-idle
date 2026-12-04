#include "sync_policy.h"

#include <math.h>

#include "features/body_sync/body_sync_types.h"
#include "sync_playback.h"

bool sync_policy_flight_returns(const sync_policy_flight_in_t *in) { return in->asleep || in->age >= SYNC_POLICY_AGE_TICKS || in->touched_body; }

float sync_policy_grace_ticks(float round_trip_ticks, float delay_ticks, uint32_t tick_hz) {
    float ticks = round_trip_ticks + delay_ticks + 1.0f, cap = SYNC_POLICY_GRACE_MAX_S * (float)tick_hz;
    return ticks < cap ? ticks : cap;
}

uint32_t sync_policy_rebind_ticks(uint32_t tick_hz) {
    return (uint32_t)ceilf(SYNC_POLICY_GRACE_MAX_S * (float)tick_hz) + sync_ticks_of(SYNC_PLAYBACK_DELAY_S, tick_hz);
}
