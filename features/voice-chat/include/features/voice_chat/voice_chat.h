#ifndef FEATURES_VOICE_CHAT_VOICE_CHAT_H
#define FEATURES_VOICE_CHAT_VOICE_CHAT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Voice between up to VOICE_CHAT_PEERS_MAX endpoints over a transport the game supplies, in a
   star: a guest sends to the hub, the hub (relay) forwards every speaker to everyone else and
   plays them all. Each remote speaker plays through its own audio-core feed (feed.h).

   One session per endpoint, game thread only. All memory is taken at open; the backend may
   allocate inside its platform SDK. Every call accepts a NULL session and does nothing. */

#ifndef VOICE_CHAT_PEERS_MAX
#define VOICE_CHAT_PEERS_MAX 8 /* slots, this endpoint's included */
#endif

typedef struct voice_chat voice_chat_t;
typedef struct voice_backend voice_backend_t;

typedef struct voice_chat_config {
    voice_backend_t *backend; /* not owned; outlives the session */
    uint8_t self;             /* this endpoint's slot */
    uint8_t hub;              /* the slot a guest sends to; ignored when relay */
    bool relay;               /* the star's hub */
    uint16_t start_ms;        /* a feed's start threshold and start deadline; 0: 80 */
    uint16_t cap_ms;          /* a feed's latency cap; 0: 250 */
    /* One packet to slot `to`: unreliable, may drop, bytes copied before return. Called inside
       update and receive. NULL: no transport (a mic test outside a room). */
    void (*send)(void *context, uint8_t to, const void *data, uint32_t size);
    void *context;
} voice_chat_config_t;

/* NULL on a bad config (no backend, a slot out of range). Opens a feed per slot; without free
   feeds or an audio device the session still records, sends and relays, and plays nothing. */
voice_chat_t *voice_chat_open(const voice_chat_config_t *config);
/* Stops recording, drops the platform's speaking hint and closes the feeds. The backend stays. */
void voice_chat_close(voice_chat_t *vc);

/* A new identity in a slot starts it fresh: sequence, feed, speaking, mute and volumes. */
void voice_chat_peer_add(voice_chat_t *vc, uint8_t slot, uint64_t identity);
void voice_chat_peer_remove(voice_chat_t *vc, uint8_t slot);

/* Every render frame, loading screens too: records, gates and sends, ages the speaking state. */
void voice_chat_update(voice_chat_t *vc, double dt_s);
/* Untrusted bytes from slot `from`. The hub takes the speaker from `from`; a guest accepts only
   packets from its hub and takes the speaker the hub stamped. */
void voice_chat_receive(voice_chat_t *vc, uint8_t from, const void *data, uint32_t size);

typedef enum voice_mic_mode {
    VOICE_MIC_OFF = 0, /* the default; self-mute is the game switching here */
    VOICE_MIC_PUSH_TO_TALK,
    VOICE_MIC_VOICE_ACTIVATED,
} voice_mic_mode_t;
void voice_chat_set_mic_mode(voice_chat_t *vc, voice_mic_mode_t mode);
void voice_chat_set_talk_held(voice_chat_t *vc, bool held);
/* Voice activation opens at this RMS level (0..1) and closes 300 ms below 0.7 of it. */
void voice_chat_set_gate(voice_chat_t *vc, float level);
/* Records and meters without sending; `hear_self` plays the own voice back. */
void voice_chat_set_mic_test(voice_chat_t *vc, bool on, bool hear_self);

void voice_chat_set_volume(voice_chat_t *vc, float gain);                    /* 0..2 */
void voice_chat_peer_set_volume(voice_chat_t *vc, uint8_t slot, float gain); /* 0..2 */
/* Drops what is queued at once; the hub still relays a speaker it muted. */
void voice_chat_peer_set_muted(voice_chat_t *vc, uint8_t slot, bool muted);
/* From voice_falloff_eval: gain 0..1, pan -1..1 (positive: right ear). */
void voice_chat_peer_set_spatial(voice_chat_t *vc, uint8_t slot, float gain, float pan);

typedef enum voice_mic_state {
    VOICE_MIC_READY = 0,
    VOICE_MIC_UNAVAILABLE, /* no capture device */
    VOICE_MIC_RESTRICTED,  /* the platform forbids this account voice */
} voice_mic_state_t;

typedef struct voice_chat_status {
    voice_mic_state_t mic;
    bool recording;    /* the backend records, the stop's tail included */
    bool transmitting; /* own voice goes out; the platform hint follows it */
    float level;       /* own RMS, 0..1 */
} voice_chat_status_t;

typedef struct voice_peer_status {
    bool present;
    bool speaking; /* heard above a floor in the last 300 ms */
    bool muted;
    bool blocked; /* by the platform's relationship; never played */
    float level;
    float queued_ms; /* audio waiting in the peer's feed */
} voice_peer_status_t;

typedef struct voice_chat_stats {
    uint32_t sent;     /* own packets */
    uint32_t received; /* accepted packets, relayed ones included */
    uint32_t stale;    /* duplicates and packets older than one already taken */
    uint32_t malformed;
    uint32_t relayed; /* packets forwarded, each counted once */
    uint32_t underruns;
    uint32_t relay_speakers_peak; /* most speakers relayed within one 300 ms */
    uint64_t sent_bytes;    /* own packets' bytes handed to the transport, per destination */
    uint64_t received_bytes;
    uint64_t relayed_bytes; /* per destination */
} voice_chat_stats_t;

voice_chat_status_t voice_chat_status(const voice_chat_t *vc);
/* False and a zeroed `out` for a slot out of range or empty. */
bool voice_chat_peer_status(const voice_chat_t *vc, uint8_t slot, voice_peer_status_t *out);
void voice_chat_stats(const voice_chat_t *vc, voice_chat_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif
