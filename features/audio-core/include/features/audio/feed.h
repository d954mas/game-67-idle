#ifndef FEATURES_AUDIO_FEED_H
#define FEATURES_AUDIO_FEED_H

#include <stdbool.h>
#include <stdint.h>

#if defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED
/* Push-PCM feeds, native only: mono int16 at the mixer's 48 kHz written by the game thread and
   played by the audio thread, one feed per remote speaker. Each feed is a ring whose start
   threshold, start deadline and latency cap are the jitter buffer:
   - waiting, it starts once start_frames are queued or once the oldest queued frame has waited
     start_frames of output, so a spurt or a tail shorter than the threshold still plays;
   - playing, a queue past max_frames drops its oldest frames down to start_frames, so clock
     drift and a burst after a stall never add latency;
   - run dry, it fades out over 5 ms, counts an underrun and waits again.
   Gain and pan become per-channel gains ramped over each audio block. Feeds go to the master
   mix: master volume, enable and pause apply; the music and SFX buses do not.

   Every feed exists from audio init; open and close only claim and release one, so nothing
   allocates after init. All calls come from the game thread. A handle goes stale at close and
   at audio shutdown: every call then does nothing and answers 0. */

#ifndef AUDIO_MAX_FEEDS
#define AUDIO_MAX_FEEDS 8
#endif
#define AUDIO_FEED_RATE 48000u
#define AUDIO_FEED_FRAMES 16384u /* per feed: 341 ms at 48 kHz */
#define AUDIO_FEED_GAIN_MAX 4.0f

typedef struct audio_feed_t {
    uint32_t value;
} audio_feed_t;
#define AUDIO_FEED_INVALID ((audio_feed_t){0})

typedef struct audio_feed_config {
    uint32_t start_frames; /* 1..max_frames; clamped */
    uint32_t max_frames;   /* start_frames..AUDIO_FEED_FRAMES; clamped */
} audio_feed_config_t;

/* INVALID when every feed is taken or audio has no device. Opens silent, at gain 1, centred. */
audio_feed_t audio_feed_open(const audio_feed_config_t *config);
void audio_feed_close(audio_feed_t feed);
/* Copies up to `frames` mono samples; returns how many fit. A caller with more than fits keeps
   the newest: after a stall the head of a burst is the stale part. */
uint32_t audio_feed_write(audio_feed_t feed, const int16_t *mono, uint32_t frames);
/* Frames written and not yet played or dropped. */
uint32_t audio_feed_queued(audio_feed_t feed);
/* Drops everything written before this call; the feed waits for its start again. */
void audio_feed_clear(audio_feed_t feed);
void audio_feed_set_gain(audio_feed_t feed, float gain); /* 0..AUDIO_FEED_GAIN_MAX; clamped */
/* -1 left .. 1 right; the far ear keeps 1 - |pan| of the gain, the near ear all of it. */
void audio_feed_set_pan(audio_feed_t feed, float pan);
/* Times the feed ran dry while playing; the end of every spurt counts once. */
uint32_t audio_feed_underruns(audio_feed_t feed);
#endif

#endif
