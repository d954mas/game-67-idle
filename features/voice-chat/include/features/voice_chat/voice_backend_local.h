#ifndef FEATURES_VOICE_CHAT_VOICE_BACKEND_LOCAL_H
#define FEATURES_VOICE_CHAT_VOICE_BACKEND_LOCAL_H

#include "features/voice_chat/voice_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A backend with no platform: PCM16 mono 48 kHz in 10 ms packets (960 B), so a feed never
   resamples. It speaks the real microphone through audio-core's mic.h, a caller's looped clip
   or PCM pushed by a test, and fakes the platform answers (no mic, restricted, blocked) on
   demand. Destroy with ops->destroy. */

enum { VOICE_LOCAL_PACKET_FRAMES = 480, VOICE_LOCAL_BLOCKED_MAX = 8 };

typedef enum voice_local_source {
    VOICE_LOCAL_LOOP = 0, /* the config's clip, from its start at each record */
    VOICE_LOCAL_PUSH,     /* voice_backend_local_push; a stop flushes a short last packet */
    /* audio-core's microphone: open while recording, so the OS indicator shows exactly that.
       Needs audio_init and AUDIO_CORE_MIC_ENABLED (voice_chat_attach sets it). The microphone is
       one per process: one MIC backend records at a time. Speech older than 200 ms is dropped,
       the stopped tail included, and so is everything queued before a ring overflow, so a slow
       frame rate never adds latency; a stop flushes a short last packet. A device that is
       missing or lost reads NO_MIC and is looked for again every 2 s of the clock (a chosen
       device must be listed itself); record does not reopen it meanwhile. A refused one (OS
       privacy) stays NO_MIC until the backend is reopened. */
    VOICE_LOCAL_MIC,
} voice_local_source_t;

typedef enum voice_local_clock {
    VOICE_LOCAL_MANUAL = 0, /* a looped clip and the mic retry advance by voice_backend_local_advance */
    VOICE_LOCAL_WALL,       /* they advance with the system clock; what a game passes */
} voice_local_clock_t;

typedef struct voice_backend_local_config {
    voice_local_source_t source;
    voice_local_clock_t clock;
    const int16_t *loop; /* borrowed; LOOP needs at least one frame */
    uint32_t loop_frames;
    uint32_t mic_device; /* MIC: AUDIO_MIC_DEFAULT_DEVICE (0) or an audio_mic_devices entry + 1 */
} voice_backend_local_config_t;

/* NULL on a bad config or no memory. */
voice_backend_t *voice_backend_local_open(const voice_backend_local_config_t *config);
/* PUSH while recording: frames taken, up to one second waiting. */
uint32_t voice_backend_local_push(voice_backend_t *backend, const int16_t *pcm, uint32_t frames);
/* MANUAL clock: time passes. A looped clip keeps at most one second of packets waiting, as a
   microphone buffer would. */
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
