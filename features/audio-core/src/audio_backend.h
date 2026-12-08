#ifndef FEATURES_AUDIO_AUDIO_BACKEND_H
#define FEATURES_AUDIO_AUDIO_BACKEND_H

#include <stdbool.h>
#include <stdint.h>

/* Resource states: 0=missing, 1=not ready, 2=ready BLOB, 3=wrong type.
   Views are borrowed only for the duration of audio_core_backend_decode_begin. */
uint32_t audio_core_resource_state(uint64_t asset_id);
bool audio_core_resource_blob_view(uint64_t asset_id, const void **bytes, uint32_t *size);

/* Decode states: 0=LOADING, 1=READY, 2=FAILED. A successful decode_begin owns
   every byte it needs before returning. Zero backend handles are invalid. */
bool audio_core_backend_init(void);
void audio_core_backend_shutdown(void);
void audio_core_backend_update(void);
uint32_t audio_core_backend_decode_begin(const void *bytes, uint32_t size);
/* A streamed clip shares the clip handles, states and destroy of decoded ones;
   it owns a copy of the encoded bytes and each voice decodes as it plays. */
uint32_t audio_core_backend_stream_open(const void *bytes, uint32_t size);
/* A streamed voice held at gain 0 this long stops decoding and resumes on the
   sample it paused on once its gain rises. */
#define AUDIO_CORE_STREAM_PARK_SECONDS 2.0
/* A stream short of its lookahead by up to this many chunks is topped up at
   pace, that many at most per update; a bigger deficit (a stall, a start, a
   slow update rate) goes to the fill, which shares a time budget between
   voices. Either way no update decodes more than the budget allows. */
#define AUDIO_CORE_STREAM_PACE_CHUNKS 3u
static inline bool audio_core_stream_deficit_fills(uint32_t deficit_frames, uint32_t chunk) {
    return deficit_frames > AUDIO_CORE_STREAM_PACE_CHUNKS * chunk;
}
uint32_t audio_core_backend_decode_state(uint32_t clip);
void audio_core_backend_clip_destroy(uint32_t clip);
uint32_t audio_core_backend_voice_play(uint32_t clip, uint32_t bus, float gain, bool loop);
bool audio_core_backend_voice_active(uint32_t voice);
void audio_core_backend_voice_stop(uint32_t voice);
void audio_core_backend_voice_set_gain(uint32_t voice, float gain);
void audio_core_backend_voice_set_pitch(uint32_t voice, float pitch);
void audio_core_backend_set_mix(float master, float music, float sfx);
void audio_core_backend_set_enabled(bool enabled);
void audio_core_backend_set_paused(bool paused);
bool audio_core_backend_user_gesture(void);
bool audio_core_backend_is_unlocked(void);

#if defined(AUDIO_MINIAUDIO_TEST_NO_DEVICE)
uint64_t audio_miniaudio_test_allocation_count(void);
uint64_t audio_miniaudio_test_per_clip_limit(void);
uint64_t audio_miniaudio_test_total_limit(void);
void audio_miniaudio_test_set_decoded_limits(uint64_t per_clip_bytes, uint64_t total_bytes);
uint64_t audio_miniaudio_test_decoded_bytes(void);
bool audio_miniaudio_test_pcm_size(uint64_t frames, uint64_t *bytes);
uint64_t audio_miniaudio_test_clip_frames(uint32_t clip);
const float *audio_miniaudio_test_clip_pcm(uint32_t clip);
/* Mixes `frames` of engine output and drops them; returns the frames mixed. */
uint64_t audio_miniaudio_test_render(uint64_t frames);
bool audio_miniaudio_test_stream_parked(uint32_t voice);
/* A streamed voice's decoder cursor, in source frames. */
uint64_t audio_miniaudio_test_stream_cursor(uint32_t voice);
/* Reads a streamed voice's own decoder at its source format, loop included. */
uint64_t audio_miniaudio_test_stream_read(uint32_t voice, float *frames_out, uint64_t frames);
#if defined(AUDIO_CORE_MIC_ENABLED) && AUDIO_CORE_MIC_ENABLED
#include "features/audio/mic.h"
/* The injected microphone; audio init resets it to one device that opens. */
void audio_miniaudio_test_mic_set_devices(uint32_t count);
/* What the next open meets: AUDIO_MIC_RECORDING, or the failure it reports. */
void audio_miniaudio_test_mic_set_outcome(audio_mic_status_t outcome);
/* Runs the device thread's push; false while the device is not running. */
bool audio_miniaudio_test_mic_deliver(const int16_t *pcm, uint32_t frames);
/* The device stops by itself, as an unplugged one does. */
void audio_miniaudio_test_mic_lose(void);
bool audio_miniaudio_test_mic_running(void);
/* Opens that started the device since audio init. */
uint32_t audio_miniaudio_test_mic_opens(void);
#endif
#endif

#endif
