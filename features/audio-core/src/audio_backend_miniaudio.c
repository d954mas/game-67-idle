#include "audio_backend.h"
#include "audio_miniaudio_config.h"

#include "../vendor/miniaudio/miniaudio.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if (defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED) || (defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED)
#include <stdatomic.h>
#endif
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
#include "features/audio/capture.h"
#endif
#if defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED
#include "features/audio/feed.h"
#endif

#define AUDIO_NATIVE_CLIPS 64u
#define AUDIO_NATIVE_VOICES 32u
#define AUDIO_NATIVE_CHANNELS 2u
#define AUDIO_NATIVE_SAMPLE_RATE 48000u
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
#define AUDIO_CAPTURE_FRAMES (1u << 18)
static float s_capture_pcm[AUDIO_CAPTURE_FRAMES * AUDIO_NATIVE_CHANNELS];
static atomic_uint s_capture_read;
static atomic_uint s_capture_write;
static atomic_bool s_capture_overflow;
static atomic_bool s_capture_mix;
static bool s_capture_active;
static bool s_capture_lockstep; /* the main thread mixes; the device stays stopped */
#endif
#define AUDIO_NATIVE_MAX_DECODED_BYTES_PER_CLIP (UINT64_C(128) * UINT64_C(1024) * UINT64_C(1024))
#define AUDIO_NATIVE_MAX_DECODED_BYTES_TOTAL (UINT64_C(256) * UINT64_C(1024) * UINT64_C(1024))

/* A decoded clip owns its PCM; a streamed one owns only its encoded bytes,
   which each of its voices decodes on the audio thread as it plays. */
typedef struct audio_native_clip_t {
    void *pcm;
    ma_uint64 frames;
    uint64_t pcm_bytes;
    void *encoded;
    uint32_t encoded_bytes;
    ma_uint32 state;
    ma_bool32 used;
} audio_native_clip_t;

/* `sound` plays the pooled buffer of a decoded clip; a streamed voice builds
   `stream` over its own `decoder` at play and tears both down at stop. */
typedef struct audio_native_voice_t {
    ma_audio_buffer_ref buffer;
    ma_sound sound;
    ma_decoder decoder;
    ma_sound stream;
    ma_bool32 buffer_initialized;
    ma_bool32 sound_initialized;
    ma_bool32 streaming;
    ma_bool32 used;
    /* A stream held silent stops and keeps its cursor, so it decodes nothing
       until its gain rises and then goes on from the frame it paused on. */
    ma_bool32 parked;
    /* Engine milliseconds the gain went to zero; negative while audible. */
    double muted_since;
    uint32_t clip;
} audio_native_voice_t;

static ma_context s_context;
static ma_engine s_engine;
static ma_sound_group s_music_group;
static ma_sound_group s_sfx_group;
static audio_native_clip_t s_clips[AUDIO_NATIVE_CLIPS];
static audio_native_voice_t s_voices[AUDIO_NATIVE_VOICES];
static ma_bool32 s_context_initialized;
static ma_bool32 s_engine_initialized;
static ma_bool32 s_music_initialized;
static ma_bool32 s_sfx_initialized;
static ma_bool32 s_available;
static ma_bool32 s_unlocked;
static ma_bool32 s_enabled;
static ma_bool32 s_paused;
static ma_bool32 s_started;
static uint64_t s_allocation_count;
static uint64_t s_decoded_pcm_bytes;
static uint64_t s_decoded_pcm_per_clip_limit;
static uint64_t s_decoded_pcm_total_limit;

static void *audio_malloc(size_t size, void *user_data) {
    (void)user_data;
    ++s_allocation_count;
    return malloc(size);
}

static void *audio_realloc(void *memory, size_t size, void *user_data) {
    (void)user_data;
    ++s_allocation_count;
    return realloc(memory, size);
}

static void audio_free(void *memory, void *user_data) {
    (void)user_data;
    free(memory);
}

static void stream_teardown(audio_native_voice_t *voice) {
    if (!voice->streaming) return;
    /* Uninit detaches the sound from the graph first, so the audio thread is
       done with the decoder before it goes. */
    ma_sound_uninit(&voice->stream);
    (void)ma_decoder_uninit(&voice->decoder);
    voice->streaming = MA_FALSE;
    voice->parked = MA_FALSE;
}

static ma_sound *voice_sound(audio_native_voice_t *voice) {
    return voice->streaming ? &voice->stream : &voice->sound;
}

static void voice_uninit(audio_native_voice_t *voice) {
    stream_teardown(voice);
    if (voice->sound_initialized) ma_sound_uninit(&voice->sound);
    if (voice->buffer_initialized) ma_audio_buffer_ref_uninit(&voice->buffer);
    memset(voice, 0, sizeof(*voice));
}

static void voice_stop(audio_native_voice_t *voice) {
    if (!voice->used) return;
    if (voice->streaming) {
        stream_teardown(voice);
        voice->used = MA_FALSE;
        return;
    }
    (void)ma_sound_stop(&voice->sound);
    (void)ma_node_detach_output_bus((ma_node *)&voice->sound, 0);
    (void)ma_audio_buffer_ref_set_data(&voice->buffer, NULL, 0);
    voice->used = MA_FALSE;
}

static void clip_destroy(audio_native_clip_t *clip) {
    if (clip->pcm != NULL) {
        if (s_decoded_pcm_bytes < clip->pcm_bytes) abort();
        s_decoded_pcm_bytes -= clip->pcm_bytes;
        audio_free(clip->pcm, NULL);
    }
    if (clip->encoded != NULL) audio_free(clip->encoded, NULL);
    memset(clip, 0, sizeof(*clip));
}

static bool decoded_pcm_size(uint64_t frames, uint64_t *bytes) {
    const uint64_t bytes_per_frame =
        (uint64_t)AUDIO_NATIVE_CHANNELS * (uint64_t)sizeof(float);
    if (bytes == NULL) return false;
    *bytes = 0;
    if (frames == 0 || frames > UINT64_MAX / bytes_per_frame) return false;
    uint64_t decoded_bytes = frames * bytes_per_frame;
    if (decoded_bytes > SIZE_MAX) return false;
    *bytes = decoded_bytes;
    return true;
}

static bool decoded_pcm_budget_allows(uint64_t decoded_bytes) {
    if (decoded_bytes > s_decoded_pcm_per_clip_limit ||
            decoded_bytes > s_decoded_pcm_total_limit) {
        return false;
    }
    return s_decoded_pcm_bytes <= s_decoded_pcm_total_limit - decoded_bytes;
}

#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
static void capture_push(const float *pcm, ma_uint32 count) {
    if (!s_capture_active || atomic_load_explicit(&s_capture_overflow, memory_order_relaxed)) return;
    const unsigned write = atomic_load_explicit(&s_capture_write, memory_order_relaxed);
    const unsigned read = atomic_load_explicit(&s_capture_read, memory_order_acquire);
    if (count > AUDIO_CAPTURE_FRAMES - (write - read)) {
        atomic_store_explicit(&s_capture_overflow, true, memory_order_release);
        return;
    }
    for (unsigned i = 0; i < count; ++i) {
        const unsigned at = (write + i) & (AUDIO_CAPTURE_FRAMES - 1u);
        s_capture_pcm[at * 2u] = pcm[i * 2u];
        s_capture_pcm[at * 2u + 1u] = pcm[i * 2u + 1u];
    }
    atomic_store_explicit(&s_capture_write, write + count, memory_order_release);
}

static void capture_callback(ma_device *device, void *output, const void *input, ma_uint32 count) {
    (void)device;
    (void)input;
    if (atomic_load_explicit(&s_capture_mix, memory_order_acquire)) {
        if (ma_engine_read_pcm_frames(&s_engine, output, count, NULL) != MA_SUCCESS) {
            memset(output, 0, (size_t)count * AUDIO_NATIVE_CHANNELS * sizeof(float));
            atomic_store_explicit(&s_capture_overflow, true, memory_order_release);
        }
    } else {
        // Keep silence on the capture clock without advancing paused voices.
        memset(output, 0, (size_t)count * AUDIO_NATIVE_CHANNELS * sizeof(float));
    }
    capture_push((const float *)output, count);
}
#endif

static void apply_run_state(void) {
    ma_bool32 should_run = s_available && s_unlocked && s_enabled && !s_paused;
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
    atomic_store_explicit(&s_capture_mix, should_run != MA_FALSE, memory_order_release);
    should_run = (should_run || s_capture_active) && !s_capture_lockstep;
#endif
#if defined(AUDIO_MINIAUDIO_TEST_NO_DEVICE)
    s_started = should_run;
#else
    if (should_run && !s_started) {
        if (ma_engine_start(&s_engine) == MA_SUCCESS) s_started = MA_TRUE;
    } else if (!should_run && s_started) {
        (void)ma_engine_stop(&s_engine);
        s_started = MA_FALSE;
    }
#endif
}

#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
static bool capture_quiesce(void) {
#if !defined(AUDIO_MINIAUDIO_TEST_NO_DEVICE)
    if (s_started && ma_engine_stop(&s_engine) != MA_SUCCESS) return false;
#endif
    s_started = MA_FALSE;
    return true;
}

bool audio_capture_begin(void) {
    if (!s_available || s_capture_active || !capture_quiesce()) return false;
    atomic_store_explicit(&s_capture_read, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_capture_write, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_capture_overflow, false, memory_order_relaxed);
    s_capture_active = true;
    apply_run_state();
    if (s_started) return true;
    s_capture_active = false;
    return false;
}

bool audio_capture_end(void) {
    if (!s_capture_active) return true;
    if (!capture_quiesce()) return false;
    s_capture_active = false;
    s_capture_lockstep = false;
    apply_run_state();
    return true;
}

bool audio_capture_begin_lockstep(void) {
    if (!s_available || s_capture_active || !capture_quiesce()) return false;
    atomic_store_explicit(&s_capture_read, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_capture_write, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_capture_overflow, false, memory_order_relaxed);
    s_capture_active = true;
    s_capture_lockstep = true;
    apply_run_state();
    return true;
}

bool audio_capture_render(float *stereo, uint32_t frames) {
    if (stereo == NULL || frames == 0u) return s_capture_lockstep;
    const size_t bytes = (size_t)frames * AUDIO_NATIVE_CHANNELS * sizeof(float);
    if (!s_capture_lockstep) {
        memset(stereo, 0, bytes);
        return false;
    }
    if (!(s_available && s_unlocked && s_enabled && !s_paused)) {
        memset(stereo, 0, bytes);
        return true;
    }
    ma_uint64 read = 0;
    if (ma_engine_read_pcm_frames(&s_engine, stereo, frames, &read) != MA_SUCCESS) {
        memset(stereo, 0, bytes);
        atomic_store_explicit(&s_capture_overflow, true, memory_order_release);
        return false;
    }
    if (read < frames) memset(stereo + read * AUDIO_NATIVE_CHANNELS, 0, (size_t)(frames - read) * AUDIO_NATIVE_CHANNELS * sizeof(float));
    return true;
}

uint32_t audio_capture_read(float *stereo, uint32_t capacity_frames) {
    if (stereo == NULL || capacity_frames == 0u) return 0u;
    const unsigned read = atomic_load_explicit(&s_capture_read, memory_order_relaxed);
    const unsigned write = atomic_load_explicit(&s_capture_write, memory_order_acquire);
    const unsigned available = write - read;
    const unsigned count = capacity_frames < available ? capacity_frames : available;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned at = (read + i) & (AUDIO_CAPTURE_FRAMES - 1u);
        stereo[i * 2u] = s_capture_pcm[at * 2u];
        stereo[i * 2u + 1u] = s_capture_pcm[at * 2u + 1u];
    }
    atomic_store_explicit(&s_capture_read, read + count, memory_order_release);
    return count;
}

bool audio_capture_failed(void) { return atomic_load_explicit(&s_capture_overflow, memory_order_acquire); }
#endif

#if defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED
// #region feeds
#define AUDIO_FEED_FADE_FRAMES 240u /* 5 ms at 48 kHz */
#define AUDIO_FEED_GENERATION_MASK 0xFFFFFFu
_Static_assert((AUDIO_FEED_FRAMES & (AUDIO_FEED_FRAMES - 1u)) == 0u, "the ring indexes by mask");
_Static_assert(AUDIO_MAX_FEEDS >= 1 && AUDIO_MAX_FEEDS <= 255, "a handle keeps its slot in 8 bits");
_Static_assert(AUDIO_FEED_RATE == AUDIO_NATIVE_SAMPLE_RATE, "a feed never resamples");
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "the audio thread reads a clear without a lock");

/* One feed: `base` first, as miniaudio reaches the source through it. The game thread owns
   the fields up to `closing`, the audio thread those from `clear_seen`; the atomics between
   are the only meeting point. */
typedef struct audio_feed_slot_t {
    ma_data_source_base base;
    ma_sound sound;
    ma_bool32 base_initialized;
    ma_bool32 sound_initialized;
    uint32_t generation; /* the open handle's; 0 while free */
    bool open;
    uint32_t start_frames;
    uint32_t max_frames;
    uint32_t cleared_at; /* write cursor at the last clear: queued counts from it until the audio thread jumps */
    bool clear_pending;  /* the audio thread has not jumped to cleared_at yet */
    uint32_t clear_count;
    uint32_t close_epoch;
    bool closing; /* closed while a read ran: reusable once `epoch` moves on */
    atomic_bool active;
    atomic_uint epoch; /* odd while the audio thread reads this feed */
    atomic_uint write; /* frames written, wrapping */
    atomic_uint read;  /* frames played or dropped, wrapping; only the audio thread moves it */
    atomic_ullong clear; /* clear count << 32 | write cursor at that clear: one store, never torn */
    atomic_uint gain_bits;
    atomic_uint pan_bits;
    atomic_uint underruns;
    uint32_t clear_seen;
    bool playing;
    uint32_t waited; /* frames of output the oldest queued frame has waited while not playing */
    uint32_t fade_in;
    float gain_l;
    float gain_r;
    int16_t ring[AUDIO_FEED_FRAMES];
} audio_feed_slot_t;

static audio_feed_slot_t s_feeds[AUDIO_MAX_FEEDS];
static uint32_t s_feed_generation; /* never reset: a handle from before a shutdown stays stale */

static uint32_t float_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static float bits_float(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/* Audio thread. Starts, caps and plays out the queue into `pcm`, which holds silence. */
static void feed_mix(audio_feed_slot_t *slot, float *pcm, uint32_t frames) {
    uint32_t read = atomic_load_explicit(&slot->read, memory_order_relaxed);
    /* Acquired before the write cursor: a clear's target is never ahead of the writes it saw. */
    const unsigned long long clear = atomic_load_explicit(&slot->clear, memory_order_acquire);
    if ((uint32_t)(clear >> 32) != slot->clear_seen) {
        slot->clear_seen = (uint32_t)(clear >> 32);
        const uint32_t target = (uint32_t)clear;
        if ((int32_t)(target - read) > 0) read = target; /* a later clear's target may already be behind a cap skip */
        slot->playing = false;
        slot->waited = 0;
    }
    const uint32_t write = atomic_load_explicit(&slot->write, memory_order_acquire);
    uint32_t queued = write - read;
    if (!slot->playing) {
        if (queued == 0u) {
            slot->waited = 0;
        } else if (queued >= slot->start_frames || slot->waited >= slot->start_frames) {
            slot->playing = true;
            slot->fade_in = 0;
        } else {
            slot->waited += frames;
        }
    }
    const float gain = bits_float(atomic_load_explicit(&slot->gain_bits, memory_order_relaxed));
    const float pan = bits_float(atomic_load_explicit(&slot->pan_bits, memory_order_relaxed));
    const float target_l = gain * (pan > 0.0f ? 1.0f - pan : 1.0f);
    const float target_r = gain * (pan < 0.0f ? 1.0f + pan : 1.0f);
    if (slot->playing) {
        if (queued > slot->max_frames) {
            read = write - slot->start_frames;
            queued = slot->start_frames;
        }
        const bool dry = queued <= frames;
        const uint32_t take = dry ? queued : frames;
        const uint32_t fade_out = take < AUDIO_FEED_FADE_FRAMES ? take : AUDIO_FEED_FADE_FRAMES;
        const float step_l = (target_l - slot->gain_l) / (float)frames;
        const float step_r = (target_r - slot->gain_r) / (float)frames;
        for (uint32_t i = 0; i < take; ++i) {
            float envelope = 1.0f;
            if (slot->fade_in < AUDIO_FEED_FADE_FRAMES) envelope = (float)++slot->fade_in / (float)AUDIO_FEED_FADE_FRAMES;
            if (dry && i + fade_out >= take) envelope *= (float)(take - i) / (float)(fade_out + 1u);
            const float sample = (float)slot->ring[(read + i) & (AUDIO_FEED_FRAMES - 1u)] * (envelope / 32768.0f);
            pcm[i * 2u] = sample * (slot->gain_l + step_l * (float)(i + 1u));
            pcm[i * 2u + 1u] = sample * (slot->gain_r + step_r * (float)(i + 1u));
        }
        read += take;
        if (dry) {
            slot->playing = false;
            slot->waited = 0;
            atomic_fetch_add_explicit(&slot->underruns, 1u, memory_order_relaxed);
        }
    }
    atomic_store_explicit(&slot->read, read, memory_order_release);
    slot->gain_l = target_l;
    slot->gain_r = target_r;
}

static ma_result feed_read(ma_data_source *source, void *out, ma_uint64 frame_count, ma_uint64 *frames_read) {
    audio_feed_slot_t *slot = (audio_feed_slot_t *)source;
    memset(out, 0, (size_t)frame_count * AUDIO_NATIVE_CHANNELS * sizeof(float));
    /* Paired with the close's store of `active` and load of `epoch` (both sequentially
       consistent): either this read sees the feed closed, or the close sees the read running. */
    atomic_fetch_add(&slot->epoch, 1u);
    if (atomic_load(&slot->active)) feed_mix(slot, (float *)out, (uint32_t)frame_count);
    atomic_fetch_add_explicit(&slot->epoch, 1u, memory_order_release);
    if (frames_read != NULL) *frames_read = frame_count; /* never at its end: the sound plays for good */
    return MA_SUCCESS;
}

static ma_result feed_format(ma_data_source *source, ma_format *format, ma_uint32 *channels, ma_uint32 *rate, ma_channel *map, size_t map_capacity) {
    (void)source;
    *format = ma_format_f32;
    *channels = AUDIO_NATIVE_CHANNELS;
    *rate = AUDIO_FEED_RATE;
    ma_channel_map_init_standard(ma_standard_channel_map_default, map, map_capacity, AUDIO_NATIVE_CHANNELS);
    return MA_SUCCESS;
}

static const ma_data_source_vtable s_feed_vtable = {feed_read, NULL, feed_format, NULL, NULL, NULL, 0};

static bool feeds_init(void) {
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) {
        audio_feed_slot_t *slot = &s_feeds[i];
        ma_data_source_config config = ma_data_source_config_init();
        config.vtable = &s_feed_vtable;
        if (ma_data_source_init(&config, &slot->base) != MA_SUCCESS) return false;
        slot->base_initialized = MA_TRUE;
        if (ma_sound_init_from_data_source(&s_engine, (ma_data_source *)&slot->base, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL,
                &slot->sound) != MA_SUCCESS) {
            return false;
        }
        slot->sound_initialized = MA_TRUE;
        if (ma_sound_start(&slot->sound) != MA_SUCCESS) return false;
    }
    return true;
}

static void feeds_cleanup(void) {
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) {
        audio_feed_slot_t *slot = &s_feeds[i];
        atomic_store(&slot->active, false);
        if (slot->sound_initialized) ma_sound_uninit(&slot->sound);
        if (slot->base_initialized) ma_data_source_uninit(&slot->base);
        slot->sound_initialized = MA_FALSE;
        slot->base_initialized = MA_FALSE;
        slot->open = false;
        slot->generation = 0;
        slot->closing = false;
    }
}

static audio_feed_slot_t *feed_slot(audio_feed_t feed) {
    const uint32_t index = feed.value & 0xFFu;
    if (index == 0u || index > AUDIO_MAX_FEEDS) return NULL;
    audio_feed_slot_t *slot = &s_feeds[index - 1u];
    return slot->open && slot->generation == (feed.value >> 8) ? slot : NULL;
}

audio_feed_t audio_feed_open(const audio_feed_config_t *config) {
    if (!s_available || config == NULL) return AUDIO_FEED_INVALID;
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) {
        audio_feed_slot_t *slot = &s_feeds[i];
        if (slot->open || !slot->sound_initialized) continue;
        if (slot->closing) {
            /* Closed while a read ran: that read only mixes one block and never blocks. */
            while (atomic_load(&slot->epoch) == slot->close_epoch) {
            }
            slot->closing = false;
        }
        uint32_t max = config->max_frames < AUDIO_FEED_FRAMES ? config->max_frames : AUDIO_FEED_FRAMES;
        uint32_t start = config->start_frames < 1u ? 1u : config->start_frames;
        if (max < start) max = start < AUDIO_FEED_FRAMES ? start : AUDIO_FEED_FRAMES;
        slot->start_frames = start < max ? start : max;
        slot->max_frames = max;
        slot->cleared_at = 0;
        slot->clear_pending = false;
        slot->clear_count = 0;
        atomic_store_explicit(&slot->write, 0u, memory_order_relaxed);
        atomic_store_explicit(&slot->read, 0u, memory_order_relaxed);
        atomic_store_explicit(&slot->clear, 0ull, memory_order_relaxed);
        atomic_store_explicit(&slot->gain_bits, float_bits(1.0f), memory_order_relaxed);
        atomic_store_explicit(&slot->pan_bits, float_bits(0.0f), memory_order_relaxed);
        atomic_store_explicit(&slot->underruns, 0u, memory_order_relaxed);
        slot->clear_seen = 0;
        slot->playing = false;
        slot->waited = 0;
        slot->fade_in = 0;
        slot->gain_l = 1.0f;
        slot->gain_r = 1.0f;
        s_feed_generation = (s_feed_generation + 1u) & AUDIO_FEED_GENERATION_MASK;
        if (s_feed_generation == 0u) s_feed_generation = 1u;
        slot->generation = s_feed_generation;
        slot->open = true;
        atomic_store(&slot->active, true); /* publishes the reset above to the audio thread */
        return (audio_feed_t){(slot->generation << 8) | (i + 1u)};
    }
    return AUDIO_FEED_INVALID;
}

void audio_feed_close(audio_feed_t feed) {
    audio_feed_slot_t *slot = feed_slot(feed);
    if (slot == NULL) return;
    slot->open = false;
    slot->generation = 0;
    atomic_store(&slot->active, false);
    slot->close_epoch = atomic_load(&slot->epoch);
    slot->closing = (slot->close_epoch & 1u) != 0u;
}

uint32_t audio_feed_write(audio_feed_t feed, const int16_t *mono, uint32_t frames) {
    audio_feed_slot_t *slot = feed_slot(feed);
    if (slot == NULL || mono == NULL) return 0;
    const uint32_t write = atomic_load_explicit(&slot->write, memory_order_relaxed);
    const uint32_t read = atomic_load_explicit(&slot->read, memory_order_acquire);
    const uint32_t room = AUDIO_FEED_FRAMES - (write - read);
    const uint32_t take = frames < room ? frames : room;
    const uint32_t at = write & (AUDIO_FEED_FRAMES - 1u);
    const uint32_t first = take < AUDIO_FEED_FRAMES - at ? take : AUDIO_FEED_FRAMES - at;
    memcpy(&slot->ring[at], mono, (size_t)first * sizeof(int16_t));
    memcpy(&slot->ring[0], mono + first, (size_t)(take - first) * sizeof(int16_t));
    atomic_store_explicit(&slot->write, write + take, memory_order_release);
    return take;
}

uint32_t audio_feed_queued(audio_feed_t feed) {
    audio_feed_slot_t *slot = feed_slot(feed);
    if (slot == NULL) return 0;
    const uint32_t write = atomic_load_explicit(&slot->write, memory_order_relaxed);
    uint32_t from = atomic_load_explicit(&slot->read, memory_order_acquire);
    if (slot->clear_pending) {
        if ((int32_t)(from - slot->cleared_at) >= 0) {
            slot->clear_pending = false;
        } else {
            from = slot->cleared_at;
        }
    }
    return write - from;
}

void audio_feed_clear(audio_feed_t feed) {
    audio_feed_slot_t *slot = feed_slot(feed);
    if (slot == NULL) return;
    slot->cleared_at = atomic_load_explicit(&slot->write, memory_order_relaxed);
    slot->clear_pending = true;
    slot->clear_count++;
    atomic_store_explicit(&slot->clear, ((unsigned long long)slot->clear_count << 32) | slot->cleared_at, memory_order_release);
}

void audio_feed_set_gain(audio_feed_t feed, float gain) {
    audio_feed_slot_t *slot = feed_slot(feed);
    if (slot == NULL) return;
    gain = gain > 0.0f ? (gain < AUDIO_FEED_GAIN_MAX ? gain : AUDIO_FEED_GAIN_MAX) : 0.0f; /* NaN reads 0 */
    atomic_store_explicit(&slot->gain_bits, float_bits(gain), memory_order_relaxed);
}

void audio_feed_set_pan(audio_feed_t feed, float pan) {
    audio_feed_slot_t *slot = feed_slot(feed);
    if (slot == NULL) return;
    pan = pan > -1.0f ? (pan < 1.0f ? pan : 1.0f) : (pan <= -1.0f ? -1.0f : 0.0f);
    atomic_store_explicit(&slot->pan_bits, float_bits(pan), memory_order_relaxed);
}

uint32_t audio_feed_underruns(audio_feed_t feed) {
    audio_feed_slot_t *slot = feed_slot(feed);
    return slot != NULL ? atomic_load_explicit(&slot->underruns, memory_order_relaxed) : 0u;
}
// #endregion
#endif

static void backend_reset(void) {
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
    s_capture_active = false;
    s_capture_lockstep = false;
    atomic_store_explicit(&s_capture_read, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_capture_write, 0u, memory_order_relaxed);
    atomic_store_explicit(&s_capture_overflow, false, memory_order_relaxed);
#endif
    memset(s_clips, 0, sizeof(s_clips));
    memset(s_voices, 0, sizeof(s_voices));
    s_context_initialized = MA_FALSE;
    s_engine_initialized = MA_FALSE;
    s_music_initialized = MA_FALSE;
    s_sfx_initialized = MA_FALSE;
    s_available = MA_FALSE;
    s_unlocked = MA_FALSE;
    s_enabled = MA_TRUE;
    s_paused = MA_FALSE;
    s_started = MA_FALSE;
    s_allocation_count = 0;
    s_decoded_pcm_bytes = 0;
    s_decoded_pcm_per_clip_limit = AUDIO_NATIVE_MAX_DECODED_BYTES_PER_CLIP;
    s_decoded_pcm_total_limit = AUDIO_NATIVE_MAX_DECODED_BYTES_TOTAL;
}

static void backend_cleanup(void) {
#if defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED
    feeds_cleanup(); /* before the engine goes; every open handle is stale after */
#endif
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_VOICES; ++i) voice_uninit(&s_voices[i]);
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_CLIPS; ++i) clip_destroy(&s_clips[i]);
    if (s_started && s_engine_initialized) (void)ma_engine_stop(&s_engine);
    if (s_sfx_initialized) ma_sound_group_uninit(&s_sfx_group);
    if (s_music_initialized) ma_sound_group_uninit(&s_music_group);
    if (s_engine_initialized) ma_engine_uninit(&s_engine);
    if (s_context_initialized) (void)ma_context_uninit(&s_context);
    backend_reset();
}

static ma_bool32 engine_and_groups_init(ma_context *context, ma_bool32 no_device) {
    ma_engine_config config = ma_engine_config_init();
    config.pContext = context;
    config.noAutoStart = MA_TRUE;
    config.noDevice = no_device;
    config.channels = AUDIO_NATIVE_CHANNELS;
    config.sampleRate = AUDIO_NATIVE_SAMPLE_RATE;
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
    config.dataCallback = capture_callback;
#endif
    config.allocationCallbacks.onMalloc = audio_malloc;
    config.allocationCallbacks.onRealloc = audio_realloc;
    config.allocationCallbacks.onFree = audio_free;
    if (ma_engine_init(&config, &s_engine) != MA_SUCCESS) return MA_FALSE;
    s_engine_initialized = MA_TRUE;
    if (ma_sound_group_init(&s_engine, 0, NULL, &s_music_group) != MA_SUCCESS) return MA_FALSE;
    s_music_initialized = MA_TRUE;
    if (ma_sound_group_init(&s_engine, 0, NULL, &s_sfx_group) != MA_SUCCESS) return MA_FALSE;
    s_sfx_initialized = MA_TRUE;
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_VOICES; ++i) {
        audio_native_voice_t *voice = &s_voices[i];
        if (ma_audio_buffer_ref_init(
                ma_format_f32,
                AUDIO_NATIVE_CHANNELS,
                NULL,
                0,
                &voice->buffer) != MA_SUCCESS) {
            return MA_FALSE;
        }
        voice->buffer_initialized = MA_TRUE;
        if (ma_sound_init_from_data_source(
                &s_engine,
                (ma_data_source *)&voice->buffer,
                MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT | MA_SOUND_FLAG_NO_SPATIALIZATION,
                NULL,
                &voice->sound) != MA_SUCCESS) {
            return MA_FALSE;
        }
        voice->sound_initialized = MA_TRUE;
    }
#if defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED
    if (!feeds_init()) return MA_FALSE;
#endif
    return MA_TRUE;
}

bool audio_core_backend_init(void) {
    backend_cleanup();
#if defined(AUDIO_MINIAUDIO_TEST_NO_DEVICE)
    if (!engine_and_groups_init(NULL, MA_TRUE)) {
        backend_cleanup();
        return false;
    }
    s_available = MA_TRUE;
    return true;
#else
#if defined(_WIN32)
    static const ma_backend backends[] = {ma_backend_wasapi, ma_backend_null};
#elif defined(__linux__)
    static const ma_backend backends[] = {ma_backend_alsa, ma_backend_pulseaudio, ma_backend_null};
#endif
    for (size_t i = 0; i < sizeof(backends) / sizeof(backends[0]); ++i) {
        ma_backend backend = backends[i];
        if (ma_context_init(&backend, 1, NULL, &s_context) != MA_SUCCESS) continue;
        s_context_initialized = MA_TRUE;
        if (backend == ma_backend_null || s_context.backend == ma_backend_null) {
            backend_cleanup();
            return false;
        }
        if (engine_and_groups_init(&s_context, MA_FALSE)) {
            s_available = MA_TRUE;
            return true;
        }
        backend_cleanup();
    }
    backend_cleanup();
    return false;
#endif
}

void audio_core_backend_shutdown(void) { backend_cleanup(); }
static double engine_ms(void) { return (double)ma_engine_get_time_in_milliseconds(&s_engine); }

void audio_core_backend_update(void) {
    if (!s_available) return;
    const double now = engine_ms();
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_VOICES; ++i) {
        audio_native_voice_t *voice = &s_voices[i];
        if (!voice->used || !voice->streaming || voice->parked || voice->muted_since < 0.0) continue;
        if (now - voice->muted_since < AUDIO_CORE_STREAM_PARK_SECONDS * 1000.0) continue;
        if (!ma_sound_is_playing(&voice->stream)) continue;
        (void)ma_sound_stop(&voice->stream);
        voice->parked = MA_TRUE;
    }
}

static ma_uint32 clip_claim(void) {
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_CLIPS; ++i) {
        if (!s_clips[i].used) {
            s_clips[i].used = MA_TRUE;
            s_clips[i].state = 2;
            return i;
        }
    }
    return AUDIO_NATIVE_CLIPS;
}

/* A stream decodes at its source rate and channel count; the sound's own
   converter takes it to the engine's, so a loop wraps before that converter
   and the resampler never sees the seam. */
static ma_decoder_config stream_decoder_config(void) {
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
    config.allocationCallbacks.onMalloc = audio_malloc;
    config.allocationCallbacks.onRealloc = audio_realloc;
    config.allocationCallbacks.onFree = audio_free;
    return config;
}

uint32_t audio_core_backend_stream_open(const void *bytes, uint32_t size) {
    if (!s_available || bytes == NULL || size == 0) return 0;
    const ma_uint32 index = clip_claim();
    if (index == AUDIO_NATIVE_CLIPS) return 0;
    audio_native_clip_t *clip = &s_clips[index];
    ma_decoder_config config = stream_decoder_config();
    ma_decoder probe;
    if (ma_decoder_init_memory(bytes, size, &config, &probe) != MA_SUCCESS) return index + 1u;
    (void)ma_decoder_uninit(&probe);
    clip->encoded = audio_malloc(size, NULL);
    if (clip->encoded == NULL) return index + 1u;
    memcpy(clip->encoded, bytes, size);
    clip->encoded_bytes = size;
    clip->state = 1;
    return index + 1u;
}

uint32_t audio_core_backend_decode_begin(const void *bytes, uint32_t size) {
    if (!s_available || bytes == NULL || size == 0) return 0;
    const ma_uint32 index = clip_claim();
    if (index == AUDIO_NATIVE_CLIPS) return 0;
    audio_native_clip_t *clip = &s_clips[index];
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, AUDIO_NATIVE_CHANNELS, AUDIO_NATIVE_SAMPLE_RATE);
    ma_decoder decoder;
    if (ma_decoder_init_memory(bytes, size, &config, &decoder) == MA_SUCCESS) {
        ma_uint64 frames = 0;
        uint64_t pcm_bytes = 0;
        if (ma_decoder_get_length_in_pcm_frames(&decoder, &frames) == MA_SUCCESS &&
                decoded_pcm_size(frames, &pcm_bytes) &&
                decoded_pcm_budget_allows(pcm_bytes)) {
            void *pcm = audio_malloc((size_t)pcm_bytes, NULL);
            if (pcm != NULL) {
                ma_uint64 frames_read = 0;
                ma_result read_result = ma_decoder_read_pcm_frames(&decoder, pcm, frames, &frames_read);
                if (read_result == MA_SUCCESS && frames_read == frames) {
                    clip->pcm = pcm;
                    clip->frames = frames;
                    clip->pcm_bytes = pcm_bytes;
                    clip->state = 1;
                    s_decoded_pcm_bytes += pcm_bytes;
                } else {
                    audio_free(pcm, NULL);
                }
            }
        }
        (void)ma_decoder_uninit(&decoder);
    }
    return index + 1u;
}

uint32_t audio_core_backend_decode_state(uint32_t clip) {
    if (clip == 0 || clip > AUDIO_NATIVE_CLIPS || !s_clips[clip - 1u].used) return 2;
    return s_clips[clip - 1u].state;
}

void audio_core_backend_clip_destroy(uint32_t clip) {
    if (clip == 0 || clip > AUDIO_NATIVE_CLIPS || !s_clips[clip - 1u].used) return;
    /* A voice reads its clip's PCM or encoded bytes on the audio thread, so
       none may outlive the clip, whatever the caller asserted. */
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_VOICES; ++i) {
        if (s_voices[i].used && s_voices[i].clip == clip) voice_stop(&s_voices[i]);
    }
    clip_destroy(&s_clips[clip - 1u]);
}

static uint32_t stream_play(audio_native_voice_t *voice, ma_uint32 index, const audio_native_clip_t *clip,
        ma_sound_group *group, float gain, bool loop) {
    ma_decoder_config config = stream_decoder_config();
    if (ma_decoder_init_memory(clip->encoded, clip->encoded_bytes, &config, &voice->decoder) != MA_SUCCESS) return 0;
    if (ma_sound_init_from_data_source(&s_engine, (ma_data_source *)&voice->decoder,
            MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT | MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &voice->stream) != MA_SUCCESS) {
        (void)ma_decoder_uninit(&voice->decoder);
        return 0;
    }
    voice->streaming = MA_TRUE;
    voice->used = MA_TRUE;
    voice->parked = MA_FALSE;
    voice->muted_since = gain > 0.0f ? -1.0 : engine_ms();
    voice->clip = (uint32_t)(clip - s_clips) + 1u;
    ma_sound_set_volume(&voice->stream, gain);
    ma_sound_set_looping(&voice->stream, loop ? MA_TRUE : MA_FALSE);
    if (ma_node_attach_output_bus((ma_node *)&voice->stream, 0, (ma_node *)group, 0) != MA_SUCCESS ||
            ma_sound_start(&voice->stream) != MA_SUCCESS) {
        voice_stop(voice);
        return 0;
    }
    return index + 1u;
}

uint32_t audio_core_backend_voice_play(uint32_t clip, uint32_t bus, float gain, bool loop) {
    if (!s_available || clip == 0 || clip > AUDIO_NATIVE_CLIPS || s_clips[clip - 1u].state != 1) return 0;
    if (bus > 1) return 0;
    ma_uint32 index = AUDIO_NATIVE_VOICES;
    for (ma_uint32 i = 0; i < AUDIO_NATIVE_VOICES; ++i) {
        if (!s_voices[i].used) { index = i; break; }
    }
    if (index == AUDIO_NATIVE_VOICES) return 0;
    audio_native_clip_t *clip_slot = &s_clips[clip - 1u];
    audio_native_voice_t *voice = &s_voices[index];
    ma_sound_group *group = bus == 0 ? &s_music_group : &s_sfx_group;
    if (clip_slot->encoded != NULL) return stream_play(voice, index, clip_slot, group, gain, loop);
    if (ma_audio_buffer_ref_set_data(&voice->buffer, clip_slot->pcm, clip_slot->frames) != MA_SUCCESS) {
        return 0;
    }
    if (ma_sound_seek_to_pcm_frame(&voice->sound, 0) != MA_SUCCESS ||
            ma_node_attach_output_bus((ma_node *)&voice->sound, 0, (ma_node *)group, 0) != MA_SUCCESS) {
        (void)ma_audio_buffer_ref_set_data(&voice->buffer, NULL, 0);
        return 0;
    }
    voice->used = MA_TRUE;
    voice->clip = clip;
    ma_sound_set_volume(&voice->sound, gain);
    /* A pooled sound keeps the pitch of its last play. */
    ma_sound_set_pitch(&voice->sound, 1.0f);
    ma_sound_set_looping(&voice->sound, loop ? MA_TRUE : MA_FALSE);
    if (ma_sound_start(&voice->sound) != MA_SUCCESS) {
        voice_stop(voice);
        return 0;
    }
    return index + 1u;
}

bool audio_core_backend_voice_active(uint32_t voice) {
    if (voice == 0 || voice > AUDIO_NATIVE_VOICES || !s_voices[voice - 1u].used) return false;
    return s_voices[voice - 1u].parked || ma_sound_is_playing(voice_sound(&s_voices[voice - 1u])) == MA_TRUE;
}

void audio_core_backend_voice_set_gain(uint32_t voice, float gain) {
    if (voice == 0 || voice > AUDIO_NATIVE_VOICES || !s_voices[voice - 1u].used) return;
    audio_native_voice_t *entry = &s_voices[voice - 1u];
    ma_sound_set_volume(voice_sound(entry), gain);
    if (!entry->streaming) return;
    if (gain > 0.0f) {
        entry->muted_since = -1.0;
        if (entry->parked) {
            entry->parked = MA_FALSE;
            (void)ma_sound_start(&entry->stream);
        }
    } else if (entry->muted_since < 0.0) {
        entry->muted_since = engine_ms();
    }
}

void audio_core_backend_voice_set_pitch(uint32_t voice, float pitch) {
    if (voice == 0 || voice > AUDIO_NATIVE_VOICES || !s_voices[voice - 1u].used) return;
    ma_sound_set_pitch(voice_sound(&s_voices[voice - 1u]), pitch);
}

void audio_core_backend_voice_stop(uint32_t voice) {
    if (voice == 0 || voice > AUDIO_NATIVE_VOICES || !s_voices[voice - 1u].used) return;
    voice_stop(&s_voices[voice - 1u]);
}

void audio_core_backend_set_mix(float master, float music, float sfx) {
    if (!s_available) return;
    (void)ma_engine_set_volume(&s_engine, master);
    ma_sound_group_set_volume(&s_music_group, music);
    ma_sound_group_set_volume(&s_sfx_group, sfx);
}

void audio_core_backend_set_enabled(bool enabled) { s_enabled = enabled ? MA_TRUE : MA_FALSE; apply_run_state(); }
void audio_core_backend_set_paused(bool paused) { s_paused = paused ? MA_TRUE : MA_FALSE; apply_run_state(); }

bool audio_core_backend_user_gesture(void) {
    if (!s_available) return false;
    s_unlocked = MA_TRUE;
    apply_run_state();
    return s_started == MA_TRUE;
}

bool audio_core_backend_is_unlocked(void) {
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
    if (s_capture_lockstep) return s_unlocked == MA_TRUE;
#endif
    return s_unlocked == MA_TRUE && s_started == MA_TRUE;
}

#if defined(AUDIO_MINIAUDIO_TEST_NO_DEVICE)
uint64_t audio_miniaudio_test_allocation_count(void) { return s_allocation_count; }
uint64_t audio_miniaudio_test_per_clip_limit(void) { return s_decoded_pcm_per_clip_limit; }
uint64_t audio_miniaudio_test_total_limit(void) { return s_decoded_pcm_total_limit; }
void audio_miniaudio_test_set_decoded_limits(uint64_t per_clip_bytes, uint64_t total_bytes) {
    if (s_decoded_pcm_bytes != 0) abort();
    s_decoded_pcm_per_clip_limit = per_clip_bytes;
    s_decoded_pcm_total_limit = total_bytes;
}
uint64_t audio_miniaudio_test_decoded_bytes(void) { return s_decoded_pcm_bytes; }
bool audio_miniaudio_test_pcm_size(uint64_t frames, uint64_t *bytes) {
    return decoded_pcm_size(frames, bytes);
}
uint64_t audio_miniaudio_test_clip_frames(uint32_t clip) {
    if (clip == 0 || clip > AUDIO_NATIVE_CLIPS || !s_clips[clip - 1u].used) return 0;
    return s_clips[clip - 1u].frames;
}
uint64_t audio_miniaudio_test_render(uint64_t frames) {
    float block[512 * AUDIO_NATIVE_CHANNELS];
    uint64_t rendered = 0;
    while (rendered < frames) {
        const ma_uint64 step = frames - rendered < 512 ? frames - rendered : 512;
        ma_uint64 read = 0;
#if defined(AUDIO_CORE_CAPTURE_ENABLED) && AUDIO_CORE_CAPTURE_ENABLED
        if (s_capture_active) {
            capture_callback(NULL, block, NULL, (ma_uint32)step);
            read = step;
        } else
#endif
        if (ma_engine_read_pcm_frames(&s_engine, block, step, &read) != MA_SUCCESS || read == 0) break;
        rendered += read;
    }
    return rendered;
}
uint64_t audio_miniaudio_test_stream_read(uint32_t voice, float *frames_out, uint64_t frames) {
    if (voice == 0 || voice > AUDIO_NATIVE_VOICES || !s_voices[voice - 1u].streaming) return 0;
    ma_decoder *decoder = &s_voices[voice - 1u].decoder;
    uint64_t total = 0;
    while (total < frames) {
        ma_uint64 read = 0;
        if (ma_data_source_read_pcm_frames((ma_data_source *)decoder,
                frames_out + total * decoder->outputChannels, frames - total, &read) != MA_SUCCESS || read == 0) {
            break;
        }
        total += read;
    }
    return total;
}
bool audio_miniaudio_test_stream_parked(uint32_t voice) {
    return voice != 0 && voice <= AUDIO_NATIVE_VOICES && s_voices[voice - 1u].parked;
}
uint64_t audio_miniaudio_test_stream_cursor(uint32_t voice) {
    ma_uint64 cursor = 0;
    if (voice == 0 || voice > AUDIO_NATIVE_VOICES || !s_voices[voice - 1u].streaming) return 0;
    (void)ma_data_source_get_cursor_in_pcm_frames((ma_data_source *)&s_voices[voice - 1u].decoder, &cursor);
    return cursor;
}
const float *audio_miniaudio_test_clip_pcm(uint32_t clip) {
    if (clip == 0 || clip > AUDIO_NATIVE_CLIPS || !s_clips[clip - 1u].used) return NULL;
    return (const float *)s_clips[clip - 1u].pcm;
}
#endif
