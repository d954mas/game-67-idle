#include "features/voice_chat/voice_backend_local.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    LOCAL_RATE = 48000,
    LOCAL_PACKET_BYTES = VOICE_LOCAL_PACKET_FRAMES * 2,
    LOCAL_WAITING_MAX = LOCAL_RATE / VOICE_LOCAL_PACKET_FRAMES, /* one second of packets */
    LOCAL_PUSH_FRAMES = 65536,                                  /* power of two, over one second */
};
_Static_assert(LOCAL_PACKET_BYTES <= VOICE_BACKEND_PACKET_MAX, "a packet fits the seam");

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

static void local_record(voice_backend_t *backend, bool on) {
    local_backend_t *b = (local_backend_t *)backend;
    if (on == b->recording) return;
    b->recording = on;
    if (!on) return;
    b->unpacked_s = 0.0;
    b->loop_at = 0;
    b->waiting = 0;
    b->wall_s = wall_now();
}

static uint32_t local_capture(voice_backend_t *backend, uint8_t *out, uint32_t capacity) {
    local_backend_t *b = (local_backend_t *)backend;
    if (out == NULL || capacity < LOCAL_PACKET_BYTES) return 0;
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

static voice_backend_status_t local_status(voice_backend_t *backend) { return ((local_backend_t *)backend)->status; }

static bool local_blocked(voice_backend_t *backend, uint64_t identity) {
    const local_backend_t *b = (const local_backend_t *)backend;
    for (uint32_t i = 0; i < b->blocked_count; ++i) {
        if (b->blocked[i] == identity) return true;
    }
    return false;
}

static void local_transmitting(voice_backend_t *backend, bool on) { ((local_backend_t *)backend)->hint = on; }

static void local_destroy(voice_backend_t *backend) { free(backend); }

static const voice_backend_ops_t s_local_ops = {local_record, local_capture, local_decode, local_status, local_blocked, local_transmitting, local_destroy, NULL};

voice_backend_t *voice_backend_local_open(const voice_backend_local_config_t *config) {
    if (config == NULL || (config->source != VOICE_LOCAL_LOOP && config->source != VOICE_LOCAL_PUSH)) return NULL;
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
    if (b != NULL && b->config.source == VOICE_LOCAL_LOOP && b->config.clock == VOICE_LOCAL_MANUAL) loop_pass(b, seconds);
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
