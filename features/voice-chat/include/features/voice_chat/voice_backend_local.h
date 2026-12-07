#ifndef FEATURES_VOICE_CHAT_VOICE_BACKEND_LOCAL_H
#define FEATURES_VOICE_CHAT_VOICE_BACKEND_LOCAL_H

#include "features/voice_chat/voice_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A backend with no microphone and no platform: PCM16 mono 48 kHz in 10 ms packets (960 B), so a
   feed never resamples. It speaks a caller's looped clip or PCM pushed by a test, and fakes
   the platform answers (no mic, restricted, blocked) on demand. Destroy with ops->destroy. */

enum { VOICE_LOCAL_PACKET_FRAMES = 480, VOICE_LOCAL_BLOCKED_MAX = 8 };

typedef enum voice_local_source {
    VOICE_LOCAL_LOOP = 0, /* the config's clip, from its start at each record */
    VOICE_LOCAL_PUSH,     /* voice_backend_local_push; a stop flushes a short last packet */
} voice_local_source_t;

typedef enum voice_local_clock {
    VOICE_LOCAL_MANUAL = 0, /* a looped clip advances by voice_backend_local_advance */
    VOICE_LOCAL_WALL,       /* a looped clip advances with the system clock */
} voice_local_clock_t;

typedef struct voice_backend_local_config {
    voice_local_source_t source;
    voice_local_clock_t clock;
    const int16_t *loop; /* borrowed; LOOP needs at least one frame */
    uint32_t loop_frames;
} voice_backend_local_config_t;

/* NULL on a bad config or no memory. */
voice_backend_t *voice_backend_local_open(const voice_backend_local_config_t *config);
/* PUSH while recording: frames taken, up to one second waiting. */
uint32_t voice_backend_local_push(voice_backend_t *backend, const int16_t *pcm, uint32_t frames);
/* A looped clip keeps at most one second of packets waiting, as a microphone buffer would. */
void voice_backend_local_advance(voice_backend_t *backend, double seconds);
void voice_backend_local_set_status(voice_backend_t *backend, voice_backend_status_t status);
void voice_backend_local_set_blocked(voice_backend_t *backend, uint64_t identity, bool blocked);
bool voice_backend_local_recording(const voice_backend_t *backend);
/* The platform hint as the session last set it. */
bool voice_backend_local_transmitting(const voice_backend_t *backend);

#ifdef __cplusplus
}
#endif

#endif
