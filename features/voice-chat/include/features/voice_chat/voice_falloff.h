#ifndef FEATURES_VOICE_CHAT_VOICE_FALLOFF_H
#define FEATURES_VOICE_CHAT_VOICE_FALLOFF_H

#include <assert.h>
#include <math.h>
#include <stdbool.h>

/* Distance and side to a feed's gain and pan, for voice_chat_peer_set_spatial. The gain falls
   linearly in dB from 1 at near_m to floor_gain at far_m and stays there, so a far speaker is
   quiet, never gone. The pan grows to pan_max with distance up to pan_full_m, so a speaker at
   one's shoulder does not jump between ears, and never empties an ear. */

typedef struct voice_falloff {
    float near_m;     /* >= 0 */
    float far_m;      /* > near_m */
    float floor_gain; /* 0..1 */
    float pan_full_m; /* > 0 */
    float pan_max;    /* 0..1 */
    bool flat;        /* everyone at gain 1, centred */
} voice_falloff_t;

/* `to_speaker` runs from the listener to the speaker; `listener_right` is the listener's right
   in the same space, unit length. Positive pan is the right ear. */
static inline void voice_falloff_eval(const voice_falloff_t *c, const float to_speaker[3], const float listener_right[3], float *gain, float *pan) {
    assert(c->near_m >= 0.0f && c->far_m > c->near_m && c->floor_gain >= 0.0f && c->floor_gain <= 1.0f);
    assert(c->pan_full_m > 0.0f && c->pan_max >= 0.0f && c->pan_max <= 1.0f);
    *gain = 1.0f;
    *pan = 0.0f;
    const float d = sqrtf(to_speaker[0] * to_speaker[0] + to_speaker[1] * to_speaker[1] + to_speaker[2] * to_speaker[2]);
    if (c->flat || !(d >= 0.001f)) return; /* also a NaN position */
    float t = (d - c->near_m) / (c->far_m - c->near_m);
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    *gain = powf(c->floor_gain, t);
    const float side = (to_speaker[0] * listener_right[0] + to_speaker[1] * listener_right[1] + to_speaker[2] * listener_right[2]) / d;
    const float reach = d < c->pan_full_m ? d / c->pan_full_m : 1.0f;
    float p = c->pan_max * side * reach;
    *pan = p > 1.0f ? 1.0f : (p < -1.0f ? -1.0f : p);
}

#endif
