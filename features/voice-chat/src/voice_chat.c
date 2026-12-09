#include "features/voice_chat/voice_chat.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "features/audio/feed.h"
#include "features/voice_chat/voice_backend.h"
#include "voice_wire.h"

#if !(defined(AUDIO_CORE_FEED_ENABLED) && AUDIO_CORE_FEED_ENABLED)
#error "voice-chat plays through audio-core feeds: define AUDIO_CORE_FEED_ENABLED=1 (voice_chat_attach does)"
#endif

_Static_assert(AUDIO_MAX_FEEDS >= VOICE_CHAT_PEERS_MAX, "every slot gets a feed");
_Static_assert(VOICE_CHAT_PEERS_MAX >= 2 && VOICE_CHAT_PEERS_MAX <= 32, "a slot travels in five bits");
_Static_assert(VOICE_BACKEND_PACKET_MAX == VOICE_WIRE_PAYLOAD_MAX, "a captured packet is one wire payload");
_Static_assert(AUDIO_FEED_RATE == 48000u, "decode produces 48 kHz");

enum { VOICE_CAPTURE_PER_UPDATE = 4, VOICE_FLUSH_MAX = 64 };
#define VOICE_HOLD_S 0.3 /* speaking, gate hangover, relay window */
#define VOICE_GATE_CLOSE 0.7f
#define VOICE_SPEAKING_FLOOR 0.01f
#define VOICE_BLOCKED_REQUERY_S 2.0
#define VOICE_TAIL_MAX_S 1.0 /* a backend still reporting a tail after this long is not waited for */

typedef struct voice_peer {
    bool present;
    bool muted;
    bool blocked;
    bool sequenced;
    uint16_t sequence;
    uint64_t identity;
    float volume;
    float spatial_gain;
    float spatial_pan;
    float level;
    double speaking_s;
    double relay_s;
    double blocked_query_s;
    audio_feed_t feed;
} voice_peer_t;

struct voice_chat {
    voice_chat_config_t config;
    voice_backend_t *backend;
    voice_peer_t peers[VOICE_CHAT_PEERS_MAX];
    voice_mic_mode_t mode;
    voice_mic_state_t mic;
    bool talk_held;
    bool mic_test;
    bool hear_self;
    bool recording;  /* asked of the backend */
    bool draining;   /* stopped; capture still answers with the tail */
    bool tail_sends; /* a push-to-talk release: the tail goes out */
    bool gate_open;
    bool transmitting; /* as last told to the backend */
    bool ptt_spoke;    /* push-to-talk was held during this recording: its tail is speech */
    double tail_s;     /* left of VOICE_TAIL_MAX_S while draining */
    float gate;
    float volume;
    float level;
    double hangover_s;
    double quiet_s; /* since the last captured packet: Steam sends nothing during silence */
    uint16_t sequence;
    uint32_t preroll_size;
    voice_chat_stats_t stats;
    uint8_t preroll[VOICE_WIRE_PACKET_MAX];
    uint8_t packet[VOICE_WIRE_PACKET_MAX];
    uint8_t relay[VOICE_WIRE_PACKET_MAX];
    int16_t pcm[VOICE_BACKEND_DECODE_FRAMES];
};

static float clampf(float value, float low, float high) { return value > low ? (value < high ? value : high) : low; /* NaN reads low */ }

static float rms(const int16_t *pcm, uint32_t frames) {
    if (frames == 0u) return 0.0f;
    double sum = 0.0;
    for (uint32_t i = 0; i < frames; ++i) sum += (double)pcm[i] * (double)pcm[i];
    return (float)(sqrt(sum / (double)frames) / 32768.0);
}

/* A write takes what fits; after a stall the head of a block is the stale part, so keep its end. */
static void feed_write_newest(audio_feed_t feed, const int16_t *pcm, uint32_t frames) {
    const uint32_t room = AUDIO_FEED_FRAMES - audio_feed_queued(feed);
    if (frames > room) {
        pcm += frames - room;
        frames = room;
    }
    (void)audio_feed_write(feed, pcm, frames);
}

/* Mute and block silence a peer; only a new identity or a removal forgets its sequence, so an
   old packet never plays or relays again while the peer stays. */
static void peer_silence(voice_peer_t *peer) {
    peer->speaking_s = 0.0;
    peer->level = 0.0f;
    audio_feed_clear(peer->feed);
}

static void peer_reset(voice_peer_t *peer) {
    peer_silence(peer);
    peer->sequenced = false;
    peer->relay_s = 0.0;
}

static voice_mic_state_t mic_state(voice_backend_status_t status) {
    return status == VOICE_BACKEND_READY ? VOICE_MIC_READY : (status == VOICE_BACKEND_RESTRICTED ? VOICE_MIC_RESTRICTED : VOICE_MIC_UNAVAILABLE);
}

static void set_transmitting(voice_chat_t *vc, bool on) {
    if (vc->transmitting == on) return;
    vc->transmitting = on;
    if (vc->backend->ops->transmitting != NULL) vc->backend->ops->transmitting(vc->backend, on);
}

// #region session
voice_chat_t *voice_chat_open(const voice_chat_config_t *config) {
    if (config == NULL || config->backend == NULL || config->backend->ops == NULL) return NULL;
    const voice_backend_ops_t *ops = config->backend->ops;
    if (ops->record == NULL || ops->capture == NULL || ops->decode == NULL || ops->status == NULL) return NULL;
    if (config->backend->codec == 0u || config->backend->codec > VOICE_CODEC_MAX) return NULL;
    if (config->self >= VOICE_CHAT_PEERS_MAX || (!config->relay && (config->hub >= VOICE_CHAT_PEERS_MAX || config->hub == config->self))) return NULL;
    voice_chat_t *vc = (voice_chat_t *)calloc(1, sizeof(*vc));
    if (vc == NULL) return NULL;
    vc->config = *config;
    vc->backend = config->backend;
    vc->volume = 1.0f;
    vc->gate = 0.05f;
    const uint32_t start_ms = config->start_ms != 0u ? config->start_ms : 80u;
    const uint32_t cap_ms = config->cap_ms != 0u ? config->cap_ms : 250u;
    const audio_feed_config_t feed = {start_ms * (AUDIO_FEED_RATE / 1000u), cap_ms * (AUDIO_FEED_RATE / 1000u)};
    for (uint32_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) {
        vc->peers[slot].volume = 1.0f;
        vc->peers[slot].spatial_gain = 1.0f;
        vc->peers[slot].feed = audio_feed_open(&feed);
    }
    return vc;
}

void voice_chat_close(voice_chat_t *vc) {
    if (vc == NULL) return;
    if (vc->recording) vc->backend->ops->record(vc->backend, false);
    set_transmitting(vc, false);
    for (uint32_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) audio_feed_close(vc->peers[slot].feed);
    free(vc);
}

void voice_chat_peer_add(voice_chat_t *vc, uint8_t slot, uint64_t identity) {
    if (vc == NULL || slot >= VOICE_CHAT_PEERS_MAX || slot == vc->config.self) return;
    voice_peer_t *peer = &vc->peers[slot];
    if (peer->present && peer->identity == identity) return;
    peer_reset(peer);
    peer->present = true;
    peer->identity = identity;
    peer->muted = false;
    peer->volume = 1.0f;
    peer->spatial_gain = 1.0f;
    peer->spatial_pan = 0.0f;
    peer->blocked = vc->backend->ops->blocked != NULL && vc->backend->ops->blocked(vc->backend, identity);
    peer->blocked_query_s = VOICE_BLOCKED_REQUERY_S;
}

void voice_chat_peer_remove(voice_chat_t *vc, uint8_t slot) {
    if (vc == NULL || slot >= VOICE_CHAT_PEERS_MAX || !vc->peers[slot].present) return;
    peer_reset(&vc->peers[slot]);
    vc->peers[slot].present = false;
}
// #endregion

// #region mic
static void send_own(voice_chat_t *vc, const uint8_t *payload, uint32_t size) {
    if (vc->config.send == NULL) return;
    voice_wire_write_header(vc->packet, vc->config.self, vc->backend->codec, vc->sequence++);
    if (payload != vc->packet + VOICE_WIRE_HEADER) memcpy(vc->packet + VOICE_WIRE_HEADER, payload, size);
    const uint32_t bytes = VOICE_WIRE_HEADER + size;
    vc->stats.sent++;
    if (!vc->config.relay) {
        vc->config.send(vc->config.context, vc->config.hub, vc->packet, bytes);
        vc->stats.sent_bytes += bytes;
        return;
    }
    for (uint8_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) {
        if (!vc->peers[slot].present) continue;
        vc->config.send(vc->config.context, slot, vc->packet, bytes);
        vc->stats.sent_bytes += bytes;
    }
}

static bool mic_wanted(const voice_chat_t *vc) {
    if (vc->mic != VOICE_MIC_READY) return false;
    return vc->mic_test || vc->mode == VOICE_MIC_VOICE_ACTIVATED || (vc->mode == VOICE_MIC_PUSH_TO_TALK && vc->talk_held);
}

/* Whether a packet captured now goes out; the voice-activation gate moves with each packet. */
static bool packet_goes_out(voice_chat_t *vc, float level, uint32_t frames) {
    if (vc->draining) return vc->tail_sends;
    if (vc->mic_test || vc->config.send == NULL) return false;
    if (vc->mode == VOICE_MIC_PUSH_TO_TALK) return vc->talk_held;
    if (vc->mode != VOICE_MIC_VOICE_ACTIVATED) return false;
    if (level >= vc->gate) {
        vc->gate_open = true;
        vc->hangover_s = VOICE_HOLD_S;
    } else if (vc->gate_open) {
        if (level >= VOICE_GATE_CLOSE * vc->gate) {
            vc->hangover_s = VOICE_HOLD_S;
        } else {
            vc->hangover_s -= (double)frames / (double)AUDIO_FEED_RATE;
            vc->gate_open = vc->hangover_s > 0.0;
        }
    }
    return vc->gate_open;
}

/* A mic test or a mode change starts the microphone's story over: nothing recorded under the
   old one goes out under the new one, so what the backend still holds is read and dropped. */
static void mic_restart(voice_chat_t *vc) {
    vc->ptt_spoke = false;
    vc->tail_sends = false;
    vc->gate_open = false;
    vc->hangover_s = 0.0;
    vc->preroll_size = 0;
    if (!vc->recording && !vc->draining) return;
    uint8_t *payload = vc->packet + VOICE_WIRE_HEADER;
    for (uint32_t n = 0; n < VOICE_FLUSH_MAX && vc->backend->ops->capture(vc->backend, payload, VOICE_WIRE_PAYLOAD_MAX) != 0u; ++n) {
    }
}

static void mic_update(voice_chat_t *vc, double dt_s) {
    const voice_backend_ops_t *ops = vc->backend->ops;
    vc->mic = mic_state(ops->status(vc->backend));
    const bool want = mic_wanted(vc);
    if (want && !vc->recording) {
        ops->record(vc->backend, true);
        vc->recording = true;
        vc->draining = false;
        vc->gate_open = false;
        vc->preroll_size = 0;
        vc->ptt_spoke = false;
        vc->quiet_s = 0.0;
    } else if (!want && vc->recording) {
        ops->record(vc->backend, false);
        vc->recording = false;
        vc->draining = true;
        vc->tail_s = VOICE_TAIL_MAX_S;
        vc->tail_sends = vc->ptt_spoke;
    }
    if (vc->recording && vc->mode == VOICE_MIC_PUSH_TO_TALK && vc->talk_held && !vc->mic_test) vc->ptt_spoke = true;
    /* OFF, a mic test, a lost microphone or no transport drop the tail */
    if (vc->draining && (vc->mode != VOICE_MIC_PUSH_TO_TALK || vc->mic_test || vc->mic != VOICE_MIC_READY || vc->config.send == NULL)) vc->tail_sends = false;
    if (vc->draining) vc->tail_s -= dt_s;
    uint8_t *payload = vc->packet + VOICE_WIRE_HEADER;
    bool captured = false;
    for (uint32_t n = 0; n < VOICE_CAPTURE_PER_UPDATE && (vc->recording || vc->draining); ++n) {
        const uint32_t size = ops->capture(vc->backend, payload, VOICE_WIRE_PAYLOAD_MAX);
        if (size == 0u || size > VOICE_WIRE_PAYLOAD_MAX) {
            /* An empty capture is only "nothing now" for a backend whose tail comes late. */
            if (vc->draining && (size != 0u || ops->tail_pending == NULL || !ops->tail_pending(vc->backend) || vc->tail_s <= 0.0)) vc->draining = false;
            break;
        }
        captured = true;
        vc->quiet_s = 0.0;
        const uint32_t frames = ops->decode(vc->backend, payload, size, vc->pcm, VOICE_BACKEND_DECODE_FRAMES);
        vc->level = rms(vc->pcm, frames);
        const bool was_open = vc->gate_open;
        if (packet_goes_out(vc, vc->level, frames)) {
            if (!vc->transmitting) set_transmitting(vc, true);
            if (!was_open && vc->gate_open && vc->preroll_size != 0u) {
                uint8_t held[VOICE_WIRE_PAYLOAD_MAX];
                memcpy(held, payload, size);
                send_own(vc, vc->preroll, vc->preroll_size);
                send_own(vc, held, size);
            } else {
                send_own(vc, payload, size);
            }
            vc->preroll_size = 0;
        } else if (!vc->mic_test && vc->mode == VOICE_MIC_VOICE_ACTIVATED) {
            memcpy(vc->preroll, payload, size);
            vc->preroll_size = size;
        }
        if (vc->mic_test && vc->hear_self) feed_write_newest(vc->peers[vc->config.self].feed, vc->pcm, frames);
    }
    if (!captured && (vc->recording || vc->draining)) {
        /* Silence that sends no packets still runs the hangover out and empties the meter. */
        vc->quiet_s += dt_s;
        if (vc->gate_open && vc->quiet_s >= vc->hangover_s) vc->gate_open = false;
        if (vc->quiet_s >= VOICE_HOLD_S) {
            vc->level = 0.0f;
            vc->preroll_size = 0; /* not the packet just before speech any more */
        }
    }
    if (!vc->recording && !vc->draining) vc->level = 0.0f;
    vc->mic = mic_state(ops->status(vc->backend)); /* a retry that failed at once never shows READY */
    const bool keeps = vc->config.send != NULL && !vc->mic_test &&
                       ((vc->recording && ((vc->mode == VOICE_MIC_PUSH_TO_TALK && vc->talk_held) || (vc->mode == VOICE_MIC_VOICE_ACTIVATED && vc->gate_open))) ||
                           (vc->draining && vc->tail_sends));
    if (!keeps) set_transmitting(vc, false);
}
// #endregion

// #region playback
void voice_chat_update(voice_chat_t *vc, double dt_s) {
    if (vc == NULL) return;
    if (!(dt_s >= 0.0)) dt_s = 0.0;
    mic_update(vc, dt_s);
    for (uint8_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) {
        voice_peer_t *peer = &vc->peers[slot];
        if (!peer->present) continue;
        peer->relay_s -= dt_s;
        peer->speaking_s -= dt_s;
        if (peer->speaking_s <= 0.0) peer->level = 0.0f;
        peer->blocked_query_s -= dt_s;
        if (peer->blocked_query_s <= 0.0) {
            peer->blocked_query_s = VOICE_BLOCKED_REQUERY_S;
            const bool blocked = vc->backend->ops->blocked != NULL && vc->backend->ops->blocked(vc->backend, peer->identity);
            if (blocked && !peer->blocked) peer_silence(peer);
            peer->blocked = blocked;
        }
        audio_feed_set_gain(peer->feed, vc->volume * peer->volume * peer->spatial_gain);
        audio_feed_set_pan(peer->feed, peer->spatial_pan);
    }
    audio_feed_set_gain(vc->peers[vc->config.self].feed, vc->volume);
}
// #endregion

// #region receive
static void relay(voice_chat_t *vc, uint8_t speaker, const void *data, uint32_t size) {
    memcpy(vc->relay, data, size);
    voice_wire_stamp(vc->relay, speaker);
    bool any = false;
    for (uint8_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) {
        if (!vc->peers[slot].present || slot == speaker) continue;
        vc->config.send(vc->config.context, slot, vc->relay, size);
        vc->stats.relayed_bytes += size;
        any = true;
    }
    if (!any) return;
    vc->stats.relayed++;
    vc->peers[speaker].relay_s = VOICE_HOLD_S;
    uint32_t speakers = 0;
    for (uint32_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) speakers += vc->peers[slot].present && vc->peers[slot].relay_s > 0.0 ? 1u : 0u;
    if (speakers > vc->stats.relay_speakers_peak) vc->stats.relay_speakers_peak = speakers;
}

void voice_chat_receive(voice_chat_t *vc, uint8_t from, const void *data, uint32_t size) {
    if (vc == NULL) return;
    voice_wire_packet_t packet;
    if (!voice_wire_parse(data, size, &packet) || packet.codec != vc->backend->codec) {
        vc->stats.malformed++;
        return;
    }
    if (!vc->config.relay && from != vc->config.hub) {
        vc->stats.malformed++;
        return;
    }
    const uint8_t speaker = vc->config.relay ? from : packet.slot;
    if (speaker >= VOICE_CHAT_PEERS_MAX || speaker == vc->config.self || !vc->peers[speaker].present) {
        vc->stats.malformed++;
        return;
    }
    voice_peer_t *peer = &vc->peers[speaker];
    /* Monotonic while present: a forward jump of any size is taken, nothing ever rewinds. */
    if (peer->sequenced && (int16_t)(uint16_t)(packet.sequence - peer->sequence) <= 0) {
        vc->stats.stale++;
        return;
    }
    peer->sequenced = true;
    peer->sequence = packet.sequence;
    vc->stats.received++;
    vc->stats.received_bytes += size;
    if (vc->config.relay && vc->config.send != NULL) relay(vc, speaker, data, size);
    if (peer->muted || peer->blocked) return;
    const uint32_t frames = vc->backend->ops->decode(vc->backend, packet.payload, packet.payload_size, vc->pcm, VOICE_BACKEND_DECODE_FRAMES);
    const float level = rms(vc->pcm, frames);
    if (level > VOICE_SPEAKING_FLOOR) {
        peer->speaking_s = VOICE_HOLD_S;
        peer->level = level;
    }
    feed_write_newest(peer->feed, vc->pcm, frames);
}
// #endregion

// #region settings and status
void voice_chat_set_mic_mode(voice_chat_t *vc, voice_mic_mode_t mode) {
    if (vc == NULL || (unsigned)mode > (unsigned)VOICE_MIC_VOICE_ACTIVATED || mode == vc->mode) return;
    mic_restart(vc);
    vc->mode = mode;
}

void voice_chat_set_talk_held(voice_chat_t *vc, bool held) {
    if (vc != NULL) vc->talk_held = held;
}

void voice_chat_set_gate(voice_chat_t *vc, float level) {
    if (vc != NULL) vc->gate = clampf(level, 0.0f, 1.0f);
}

void voice_chat_set_mic_test(voice_chat_t *vc, bool on, bool hear_self) {
    if (vc == NULL) return;
    if (!(on && hear_self)) audio_feed_clear(vc->peers[vc->config.self].feed);
    if (on != vc->mic_test) mic_restart(vc);
    vc->mic_test = on;
    vc->hear_self = hear_self;
}

void voice_chat_set_volume(voice_chat_t *vc, float gain) {
    if (vc != NULL) vc->volume = clampf(gain, 0.0f, 2.0f);
}

void voice_chat_peer_set_volume(voice_chat_t *vc, uint8_t slot, float gain) {
    if (vc != NULL && slot < VOICE_CHAT_PEERS_MAX) vc->peers[slot].volume = clampf(gain, 0.0f, 2.0f);
}

void voice_chat_peer_set_muted(voice_chat_t *vc, uint8_t slot, bool muted) {
    if (vc == NULL || slot >= VOICE_CHAT_PEERS_MAX) return;
    voice_peer_t *peer = &vc->peers[slot];
    if (muted && !peer->muted) peer_silence(peer);
    peer->muted = muted;
}

void voice_chat_peer_set_spatial(voice_chat_t *vc, uint8_t slot, float gain, float pan) {
    if (vc == NULL || slot >= VOICE_CHAT_PEERS_MAX) return;
    vc->peers[slot].spatial_gain = clampf(gain, 0.0f, 1.0f);
    vc->peers[slot].spatial_pan = clampf(pan, -1.0f, 1.0f);
}

voice_chat_status_t voice_chat_status(const voice_chat_t *vc) {
    voice_chat_status_t status = {VOICE_MIC_READY, false, false, 0.0f};
    if (vc == NULL) return status;
    status.mic = vc->mic;
    status.recording = vc->recording || vc->draining;
    status.transmitting = vc->transmitting;
    status.level = vc->level;
    return status;
}

bool voice_chat_peer_status(const voice_chat_t *vc, uint8_t slot, voice_peer_status_t *out) {
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    if (vc == NULL || slot >= VOICE_CHAT_PEERS_MAX || !vc->peers[slot].present) return false;
    const voice_peer_t *peer = &vc->peers[slot];
    out->present = true;
    out->speaking = peer->speaking_s > 0.0;
    out->muted = peer->muted;
    out->blocked = peer->blocked;
    out->level = peer->level;
    out->queued_ms = (float)audio_feed_queued(peer->feed) * 1000.0f / (float)AUDIO_FEED_RATE;
    return true;
}

void voice_chat_stats(const voice_chat_t *vc, voice_chat_stats_t *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (vc == NULL) return;
    *out = vc->stats;
    for (uint32_t slot = 0; slot < VOICE_CHAT_PEERS_MAX; ++slot) out->underruns += audio_feed_underruns(vc->peers[slot].feed);
}
// #endregion
