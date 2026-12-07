#ifndef FEATURES_VOICE_CHAT_VOICE_BACKEND_H
#define FEATURES_VOICE_CHAT_VOICE_BACKEND_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What a session needs from a voice platform: a recorder that hands out whole encoded packets
   and a decoder for any speaker's packets. Capture and encode are one step because a platform
   such as Steam fuses them. A stateful codec adds per-speaker calls when it lands.

   A private platform fills the same table with a codec id from VOICE_CODEC_PRIVATE_FIRST, answers
   `status` and `blocked` from its own privacy rules, and runs voice_backend_contract. */

typedef struct voice_backend voice_backend_t;

enum {
    VOICE_CODEC_LOCAL_PCM16 = 1,
    VOICE_CODEC_STEAM = 2,
    VOICE_CODEC_PRIVATE_FIRST = 32,
    VOICE_CODEC_MAX = 63, /* six bits on the wire */
};

/* Largest packet capture hands out, and mono 48 kHz frames decode may produce from one. */
enum { VOICE_BACKEND_PACKET_MAX = 1024, VOICE_BACKEND_DECODE_FRAMES = 48000 };

typedef enum voice_backend_status {
    VOICE_BACKEND_READY = 0,
    VOICE_BACKEND_NO_MIC,
    VOICE_BACKEND_RESTRICTED,
} voice_backend_status_t;

typedef struct voice_backend_ops {
    /* Off: capture keeps handing out the recorded tail; see tail_pending. */
    void (*record)(voice_backend_t *backend, bool on);
    /* One whole packet of at most `capacity` bytes; 0: none now. */
    uint32_t (*capture)(voice_backend_t *backend, uint8_t *out, uint32_t capacity);
    /* Mono 48 kHz frames from any speaker's packet; 0 for bytes it cannot read. */
    uint32_t (*decode)(voice_backend_t *backend, const uint8_t *data, uint32_t size, int16_t *pcm, uint32_t capacity_frames);
    voice_backend_status_t (*status)(voice_backend_t *backend);
    bool (*blocked)(voice_backend_t *backend, uint64_t identity); /* NULL: nobody is blocked */
    void (*transmitting)(voice_backend_t *backend, bool on);      /* NULL: no platform hint */
    void (*destroy)(voice_backend_t *backend);
    /* After a stop: true while the tail is still coming, so an empty capture means "not yet".
       NULL: the tail is out at the first empty capture. */
    bool (*tail_pending)(voice_backend_t *backend);
} voice_backend_ops_t;

struct voice_backend {
    const voice_backend_ops_t *ops;
    uint8_t codec; /* 1..VOICE_CODEC_MAX */
};

#ifdef __cplusplus
}
#endif

#endif
