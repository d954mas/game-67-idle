#include "features/voice_chat/voice_backend_local.h"

#include "features/audio/mic.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    LOCAL_RATE = 48000,
    LOCAL_PACKET_BYTES = VOICE_LOCAL_PACKET_FRAMES * 2,
    LOCAL_WAITING_MAX = LOCAL_RATE / VOICE_LOCAL_PACKET_FRAMES, /* one second of packets */
    LOCAL_PUSH_FRAMES = 65536,                                  /* power of two, over one second */
    LOCAL_MIC_BACKLOG = LOCAL_RATE / 5,                         /* 200 ms: older speech is stale */
};
#define LOCAL_MIC_RETRY_S 2.0
_Static_assert(LOCAL_PACKET_BYTES <= VOICE_BACKEND_PACKET_MAX, "a packet fits the seam");
_Static_assert(AUDIO_MIC_RATE == LOCAL_RATE, "mic frames are packet frames");

typedef struct local_backend {
    voice_backend_t base; /* first: the seam hands out this pointer */
    voice_backend_local_config_t config;
    voice_backend_status_t status;
    bool recording;
    bool hint;
    uint32_t blocked_count;
    uint64_t blocked[VOICE_LOCAL_BLOCKED_MAX];
    double unpacked_s; /* LOOP: recorded time not yet a whole packet */
    uint32_t waiting;  /* LOOP: whole packets ready */
    uint32_t loop_at;
    double wall_s;
    uint32_t push_read; /* PUSH: ring cursors, wrapping */
    uint32_t push_write;
    double clock_s;                  /* MANUAL: time advanced so far */
    bool mic_open;                   /* MIC: this backend opened the device and has not closed it */
    bool mic_tail;                   /* MIC: the shared ring holds what this backend recorded */
    uint32_t mic_generation;         /* MIC: audio_mic_generation of this backend's open */
    bool mic_down;                   /* MIC: the device failed; mic_failure says how */
    audio_mic_status_t mic_failure;
    double mic_retry_at;             /* MIC: when a missing device is looked for again */
    uint32_t mic_dropped_seen;       /* MIC: audio_mic_dropped at the last capture */
    int16_t push[LOCAL_PUSH_FRAMES];
} local_backend_t;

static double wall_now(void) {
    struct timespec now;
    if (timespec_get(&now, TIME_UTC) != TIME_UTC) return 0.0;
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

static void loop_pass(local_backend_t *b, double seconds) {
    if (!b->recording || !(seconds > 0.0)) return;
    b->unpacked_s += seconds;
    const double packet_s = (double)VOICE_LOCAL_PACKET_FRAMES / (double)LOCAL_RATE;
    while (b->unpacked_s >= packet_s) {
        b->unpacked_s -= packet_s;
        if (b->waiting == LOCAL_WAITING_MAX) {
            b->loop_at = (b->loop_at + VOICE_LOCAL_PACKET_FRAMES) % b->config.loop_frames; /* the oldest is lost */
        } else {
            b->waiting++;
        }
    }
}

static void put_le16(uint8_t *out, int16_t value) {
    out[0] = (uint8_t)((uint16_t)value & 0xFFu);
    out[1] = (uint8_t)((uint16_t)value >> 8);
}

static double backend_now(const local_backend_t *b) { return b->config.clock == VOICE_LOCAL_WALL ? wall_now() : b->clock_s; }

static void mic_failed(local_backend_t *b, audio_mic_status_t status) {
    if (b->mic_down) return;
    b->mic_down = true;
    /* Closed under a recording backend (an audio restart) is a loss like any other. */
    b->mic_failure = status == AUDIO_MIC_CLOSED || status == AUDIO_MIC_RECORDING ? AUDIO_MIC_LOST : status;
    b->mic_retry_at = backend_now(b) + LOCAL_MIC_RETRY_S;
}

static void mic_check(local_backend_t *b) {
    if (!b->recording || !b->mic_open) return;
    const audio_mic_status_t status = audio_mic_status();
    if (status != AUDIO_MIC_RECORDING) mic_failed(b, status);
}

static uint32_t mic_capture(local_backend_t *b, uint8_t *out) {
    mic_check(b);
    if (b->mic_tail && audio_mic_generation() != b->mic_generation) b->mic_tail = false; /* reopened by another */
    if (!b->mic_tail) return 0;
    /* A full ring kept its oldest frames and dropped newer ones: what waits predates a gap, so
       none of it is the newest speech. */
    const uint32_t dropped = audio_mic_dropped();
    if (dropped != b->mic_dropped_seen) {
        b->mic_dropped_seen = dropped;
        (void)audio_mic_skip(audio_mic_queued());
    }
    const uint32_t queued = audio_mic_queued();
    if (queued > LOCAL_MIC_BACKLOG) (void)audio_mic_skip(queued - LOCAL_MIC_BACKLOG);
    if (b->recording && audio_mic_queued() < VOICE_LOCAL_PACKET_FRAMES) return 0; /* only a stop flushes a short packet */
    int16_t pcm[VOICE_LOCAL_PACKET_FRAMES];
    const uint32_t frames = audio_mic_read(pcm, VOICE_LOCAL_PACKET_FRAMES);
    if (!b->recording && frames == 0u) b->mic_tail = false;
    for (uint32_t i = 0; i < frames; ++i) put_le16(out + i * 2u, pcm[i]);
    return frames * 2u;
}

static void mic_record(local_backend_t *b, bool on) {
    if (!on) {
        if (b->mic_open) audio_mic_close(); /* what it recorded stays readable: the tail */
        b->mic_open = false;
        return;
    }
    b->mic_tail = false;
    if (b->mic_down) return; /* only the status retry brings a failed device back */
    const audio_mic_status_t status = audio_mic_open(b->config.mic_device);
    if (status != AUDIO_MIC_RECORDING) {
        mic_failed(b, status);
        return;
    }
    b->mic_open = true;
    b->mic_tail = true;
    b->mic_generation = audio_mic_generation();
    b->mic_dropped_seen = 0; /* open zeroes the count */
}

static void local_record(voice_backend_t *backend, bool on) {
    local_backend_t *b = (local_backend_t *)backend;
    if (on == b->recording) return;
    b->recording = on;
    if (b->config.source == VOICE_LOCAL_MIC) mic_record(b, on);
    if (!on) return;
    b->unpacked_s = 0.0;
    b->loop_at = 0;
    b->waiting = 0;
    b->wall_s = wall_now();
}

static uint32_t local_capture(voice_backend_t *backend, uint8_t *out, uint32_t capacity) {
    local_backend_t *b = (local_backend_t *)backend;
    if (out == NULL || capacity < LOCAL_PACKET_BYTES) return 0;
    if (b->config.source == VOICE_LOCAL_MIC) return mic_capture(b, out);
    if (b->config.source == VOICE_LOCAL_PUSH) {
        const uint32_t queued = b->push_write - b->push_read;
        uint32_t frames = queued < VOICE_LOCAL_PACKET_FRAMES ? queued : VOICE_LOCAL_PACKET_FRAMES;
        if (b->recording && frames < VOICE_LOCAL_PACKET_FRAMES) return 0; /* only a stop flushes a short packet */
        for (uint32_t i = 0; i < frames; ++i) put_le16(out + i * 2u, b->push[(b->push_read + i) & (LOCAL_PUSH_FRAMES - 1u)]);
        b->push_read += frames;
        return frames * 2u;
    }
    if (b->recording && b->config.clock == VOICE_LOCAL_WALL) {
        const double now = wall_now();
        loop_pass(b, now - b->wall_s);
        b->wall_s = now;
    }
    if (b->waiting == 0u) return 0;
    b->waiting--;
    for (uint32_t i = 0; i < VOICE_LOCAL_PACKET_FRAMES; ++i) {
        put_le16(out + i * 2u, b->config.loop[b->loop_at]);
        b->loop_at = b->loop_at + 1u == b->config.loop_frames ? 0u : b->loop_at + 1u;
    }
    return LOCAL_PACKET_BYTES;
}

static uint32_t local_decode(voice_backend_t *backend, const uint8_t *data, uint32_t size, int16_t *pcm, uint32_t capacity_frames) {
    (void)backend;
    if (data == NULL || pcm == NULL || (size & 1u) != 0u) return 0;
    uint32_t frames = size / 2u;
    if (frames > capacity_frames) frames = capacity_frames;
    for (uint32_t i = 0; i < frames; ++i) pcm[i] = (int16_t)(uint16_t)(data[i * 2u] | (data[i * 2u + 1u] << 8));
    return frames;
}

static voice_backend_status_t local_status(voice_backend_t *backend) {
    local_backend_t *b = (local_backend_t *)backend;
    if (b->status != VOICE_BACKEND_READY || b->config.source != VOICE_LOCAL_MIC) return b->status;
    mic_check(b);
    if (!b->mic_down) return VOICE_BACKEND_READY;
    /* Listing devices never opens one, so looking again is private; a refusal waits for the
       player to change the OS setting and reopen voice. A chosen device must be listed itself. */
    if (!b->recording && b->mic_failure != AUDIO_MIC_DENIED && backend_now(b) >= b->mic_retry_at) {
        const uint32_t needed = b->config.mic_device == AUDIO_MIC_DEFAULT_DEVICE ? 1u : b->config.mic_device;
        if (audio_mic_devices(NULL, 0) >= needed) {
            b->mic_down = false;
            return VOICE_BACKEND_READY;
        }
        b->mic_retry_at = backend_now(b) + LOCAL_MIC_RETRY_S;
    }
    return VOICE_BACKEND_NO_MIC;
}

static bool local_blocked(voice_backend_t *backend, uint64_t identity) {
    const local_backend_t *b = (const local_backend_t *)backend;
    for (uint32_t i = 0; i < b->blocked_count; ++i) {
        if (b->blocked[i] == identity) return true;
    }
    return false;
}

static void local_transmitting(voice_backend_t *backend, bool on) { ((local_backend_t *)backend)->hint = on; }

static void local_destroy(voice_backend_t *backend) {
    const local_backend_t *b = (const local_backend_t *)backend;
    if (b->config.source == VOICE_LOCAL_MIC && b->mic_open) audio_mic_close();
    free(backend);
}

static const voice_backend_ops_t s_local_ops = {local_record, local_capture, local_decode, local_status, local_blocked, local_transmitting, local_destroy, NULL};

voice_backend_t *voice_backend_local_open(const voice_backend_local_config_t *config) {
    if (config == NULL || (config->source != VOICE_LOCAL_LOOP && config->source != VOICE_LOCAL_PUSH && config->source != VOICE_LOCAL_MIC)) return NULL;
    if (config->clock != VOICE_LOCAL_MANUAL && config->clock != VOICE_LOCAL_WALL) return NULL;
    if (config->source == VOICE_LOCAL_LOOP && (config->loop == NULL || config->loop_frames == 0u)) return NULL;
    local_backend_t *b = (local_backend_t *)calloc(1, sizeof(*b));
    if (b == NULL) return NULL;
    b->base.ops = &s_local_ops;
    b->base.codec = VOICE_CODEC_LOCAL_PCM16;
    b->config = *config;
    return &b->base;
}

uint32_t voice_backend_local_push(voice_backend_t *backend, const int16_t *pcm, uint32_t frames) {
    local_backend_t *b = (local_backend_t *)backend;
    if (b == NULL || pcm == NULL || !b->recording || b->config.source != VOICE_LOCAL_PUSH) return 0;
    const uint32_t room = LOCAL_RATE - (b->push_write - b->push_read);
    const uint32_t take = frames < room ? frames : room;
    for (uint32_t i = 0; i < take; ++i) b->push[(b->push_write + i) & (LOCAL_PUSH_FRAMES - 1u)] = pcm[i];
    b->push_write += take;
    return take;
}

void voice_backend_local_advance(voice_backend_t *backend, double seconds) {
    local_backend_t *b = (local_backend_t *)backend;
    if (b == NULL || b->config.clock != VOICE_LOCAL_MANUAL || !(seconds > 0.0)) return;
    b->clock_s += seconds;
    if (b->config.source == VOICE_LOCAL_LOOP) loop_pass(b, seconds);
}

void voice_backend_local_set_status(voice_backend_t *backend, voice_backend_status_t status) {
    if (backend != NULL) ((local_backend_t *)backend)->status = status;
}

void voice_backend_local_set_blocked(voice_backend_t *backend, uint64_t identity, bool blocked) {
    local_backend_t *b = (local_backend_t *)backend;
    if (b == NULL) return;
    for (uint32_t i = 0; i < b->blocked_count; ++i) {
        if (b->blocked[i] != identity) continue;
        if (!blocked) b->blocked[i] = b->blocked[--b->blocked_count];
        return;
    }
    if (blocked && b->blocked_count < VOICE_LOCAL_BLOCKED_MAX) b->blocked[b->blocked_count++] = identity;
}

bool voice_backend_local_recording(const voice_backend_t *backend) { return backend != NULL && ((const local_backend_t *)backend)->recording; }

bool voice_backend_local_transmitting(const voice_backend_t *backend) { return backend != NULL && ((const local_backend_t *)backend)->hint; }
