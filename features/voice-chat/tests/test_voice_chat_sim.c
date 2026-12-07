#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "audio_backend.h"
#include "coop_test_world.h"
#include "features/audio/capture.h"
#include "features/audio/feed.h"
#include "features/voice_chat/voice_backend_local.h"
#include "features/voice_chat/voice_chat.h"

/* The stand: a host and three guests seated by coop-net on a simulated network, voice on the
   session's extra lane exactly as a game wires it, all four mixing into one lockstep audio
   engine. Every speaker's PCM carries its slot and packet index, so a listener's decoder sees
   whether speech arrives in order. */

_Static_assert(AUDIO_MAX_FEEDS >= 4 * VOICE_CHAT_PEERS_MAX, "the stand builds audio with a feed per slot of every endpoint");

enum { SIDES = 4, GUESTS = SIDES - 1, LANE_VOICE = COOP_LANE_COUNT, BUILD = 21, TICK_FRAMES = 800 };
#define DT (1.0 / 60.0)
#define CAP_MS 250.0f

typedef struct listener {
    voice_backend_t base; /* first: the seam's pointer */
    voice_backend_t *inner;
    uint8_t slot;
    bool seen[VOICE_CHAT_PEERS_MAX];
    uint16_t last[VOICE_CHAT_PEERS_MAX];
    uint32_t frames[VOICE_CHAT_PEERS_MAX];
    uint32_t backwards;
    uint64_t trace;
} listener_t;

typedef struct side {
    coop_world_t *world;
    int index; /* COOP_WORLD_HOST or a guest */
    uint8_t slot;
    voice_chat_t *vc;
    voice_backend_t *mic; /* the inner backend */
    listener_t *ear;
    bool talking;
    uint32_t pushed;
    uint32_t voice_dropped;
} side_t;

static coop_world_t s_world;
static side_t s_sides[SIDES];
static listener_t s_ears[SIDES];
static float s_out[2 * TICK_FRAMES];
static int16_t s_pcm[TICK_FRAMES];
static float s_worst_queued_ms;

// #region marked speech
static uint32_t inner_capture(voice_backend_t *b, uint8_t *out, uint32_t capacity) {
    listener_t *ear = (listener_t *)b;
    return ear->inner->ops->capture(ear->inner, out, capacity);
}

static void inner_record(voice_backend_t *b, bool on) { ((listener_t *)b)->inner->ops->record(((listener_t *)b)->inner, on); }

static voice_backend_status_t inner_status(voice_backend_t *b) { return ((listener_t *)b)->inner->ops->status(((listener_t *)b)->inner); }

static void inner_transmitting(voice_backend_t *b, bool on) { ((listener_t *)b)->inner->ops->transmitting(((listener_t *)b)->inner, on); }

static void inner_destroy(voice_backend_t *b) { (void)b; }

/* Each sample is slot << 12 | packet index: the index of a speaker never goes back. */
static uint32_t marked_decode(voice_backend_t *b, const uint8_t *data, uint32_t size, int16_t *pcm, uint32_t capacity) {
    listener_t *ear = (listener_t *)b;
    const uint32_t frames = ear->inner->ops->decode(ear->inner, data, size, pcm, capacity);
    for (uint32_t i = 0; i < frames; ++i) {
        const uint16_t sample = (uint16_t)pcm[i];
        const uint8_t speaker = (uint8_t)((sample >> 12) & 7u);
        const uint16_t index = (uint16_t)(sample & 0xFFFu);
        if (speaker == ear->slot) continue; /* the own meter decode */
        if (ear->seen[speaker] && (int16_t)(uint16_t)((uint16_t)(index - ear->last[speaker]) << 4) < 0) ear->backwards++;
        ear->seen[speaker] = true;
        ear->last[speaker] = index;
        ear->frames[speaker]++;
        ear->trace = (ear->trace ^ sample) * 0x100000001B3ULL;
    }
    return frames;
}

static const voice_backend_ops_t s_marked_ops = {inner_record, inner_capture, marked_decode, inner_status, NULL, inner_transmitting, inner_destroy, NULL};

static void push_marked(side_t *side, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) s_pcm[i] = (int16_t)(((uint32_t)side->slot << 12) | (((side->pushed + i) / VOICE_LOCAL_PACKET_FRAMES) & 0xFFFu));
    side->pushed += voice_backend_local_push(side->mic, s_pcm, frames);
}
// #endregion

// #region the game's glue
static coop_session_t *session_of(const side_t *side) { return side->index == COOP_WORLD_HOST ? side->world->host : side->world->guest[side->index]; }

static net_link_t *link_of(const side_t *side) { return side->index == COOP_WORLD_HOST ? side->world->host_link : side->world->guest_link[side->index]; }

static void voice_send(void *context, uint8_t to, const void *data, uint32_t size) {
    side_t *side = context;
    const net_link_peer_t peer = coop_session_peer(session_of(side), to);
    if (peer == NET_LINK_PEER_NONE) return;
    const net_link_send_result_t result = net_link_send(link_of(side), peer, LANE_VOICE, NET_LINK_SEND_UNRELIABLE | NET_LINK_SEND_NO_DELAY, data, size);
    side->voice_dropped += result == NET_LINK_SEND_DROPPED ? 1u : 0u;
}

static side_t *side_at(int index) { return &s_sides[index == COOP_WORLD_HOST ? 0 : index + 1]; }

static void on_event(void *context, coop_world_t *world, int index, const coop_event_t *event) {
    (void)context;
    (void)world;
    side_t *side = side_at(index);
    if (event->type == COOP_EVENT_EXTRA && event->lane == LANE_VOICE) voice_chat_receive(side->vc, event->seat, event->data, event->size);
}
// #endregion

// #region stand
typedef struct stand_traffic {
    bool paint;
    uint32_t state_dropped;
    uint32_t state_sent;
    uint32_t records_full;
} stand_traffic_t;

static stand_traffic_t s_traffic;

static void on_tick(void *context, coop_world_t *world, int index) {
    (void)context;
    side_t *side = side_at(index);
    if (s_traffic.paint) {
        coop_session_t *session = index == COOP_WORLD_HOST ? world->host : world->guest[index];
        uint8_t state[300] = {1}, record[200] = {2};
        const bool burst = coop_session_tick(session) % 30u == 0u;
        if (index == COOP_WORLD_HOST) {
            for (uint8_t seat = 1; seat <= GUESTS; ++seat) {
                const coop_send_result_t result = coop_session_send_state(session, seat, state, sizeof(state), NULL);
                s_traffic.state_sent++;
                s_traffic.state_dropped += result == COOP_SEND_DROPPED ? 1u : 0u;
                for (int r = 0; burst && r < 24; ++r) s_traffic.records_full += coop_session_send_record(session, seat, record, sizeof(record)) == COOP_SEND_FULL ? 1u : 0u;
            }
        } else {
            const coop_send_result_t result = coop_session_send_state(session, COOP_SEAT_HOST, state, 120, NULL);
            s_traffic.state_sent++;
            s_traffic.state_dropped += result == COOP_SEND_DROPPED ? 1u : 0u;
            for (int r = 0; burst && r < 24; ++r) s_traffic.records_full += coop_session_send_record(session, COOP_SEAT_HOST, record, sizeof(record)) == COOP_SEND_FULL ? 1u : 0u;
        }
    }
    if (side->vc == NULL) return;
    if (side->talking) {
        voice_chat_set_talk_held(side->vc, true);
        if (side->mic->codec == VOICE_CODEC_LOCAL_PCM16) push_marked(side, TICK_FRAMES);
    } else {
        voice_chat_set_talk_held(side->vc, false);
    }
    voice_chat_update(side->vc, DT);
}

static void stand_open(uint64_t seed, const net_link_conditions_t *path) {
    memset(&s_traffic, 0, sizeof(s_traffic));
    net_link_sim_config_t config = {0};
    config.lanes.count = COOP_LANE_COUNT + 1;
    config.lanes.priority[LANE_VOICE] = 0;
    config.lanes.weight[LANE_VOICE] = COOP_LANE_WEIGHT_EXTRA;
    coop_world_open(&s_world, seed, GUESTS, &config);
    coop_side_config_t host = {.seats = SIDES, .build_key = BUILD, .extra_lanes = 1, .baseline_max = 65536};
    coop_world_host(&s_world, &host);
    for (int guest = 0; guest < GUESTS; ++guest) {
        coop_side_config_t side = {.identity = 500u + (uint64_t)guest, .player_key = 1u + (uint64_t)guest, .build_key = BUILD, .extra_lanes = 1, .baseline_max = 65536};
        coop_world_join(&s_world, guest, &side);
        coop_world_run(&s_world, 0.3);
        TEST_ASSERT_NOT_EQUAL(COOP_SEAT_NONE, coop_session_seat(s_world.guest[guest]));
    }
    for (int guest = 0; guest < GUESTS && path != NULL; ++guest) coop_world_conditions(&s_world, guest, path, path);
    s_world.on_event = on_event;
    s_world.on_tick = on_tick;
}

/* Opens voice on every side, each with `make` as its microphone. */
static void stand_voice(voice_backend_t *(*make)(uint8_t slot)) {
    for (int i = 0; i < SIDES; ++i) {
        side_t *side = &s_sides[i];
        listener_t *ear = &s_ears[i];
        *side = (side_t){.world = &s_world, .index = i == 0 ? COOP_WORLD_HOST : i - 1};
        side->slot = coop_session_seat(session_of(side));
        side->mic = make(side->slot);
        *ear = (listener_t){.base = {&s_marked_ops, side->mic->codec}, .inner = side->mic, .slot = side->slot};
        side->ear = ear;
        side->vc = voice_chat_open(&(voice_chat_config_t){
            .backend = &ear->base, .self = side->slot, .hub = COOP_SEAT_HOST, .relay = i == 0, .cap_ms = (uint16_t)CAP_MS, .send = voice_send, .context = side});
        TEST_ASSERT_NOT_NULL(side->vc);
        voice_chat_set_mic_mode(side->vc, VOICE_MIC_PUSH_TO_TALK);
    }
    for (int a = 0; a < SIDES; ++a) {
        for (int b = 0; b < SIDES; ++b) voice_chat_peer_add(s_sides[a].vc, s_sides[b].slot, 900u + s_sides[b].slot);
    }
}

static void stand_run(double seconds) {
    for (double t = 0.0; t < seconds; t += DT) {
        coop_world_step(&s_world);
        TEST_ASSERT_TRUE(audio_capture_render(s_out, TICK_FRAMES));
        for (int a = 0; a < SIDES && s_sides[a].vc != NULL; ++a) {
            for (int b = 0; b < SIDES; ++b) {
                voice_peer_status_t status;
                if (!voice_chat_peer_status(s_sides[a].vc, s_sides[b].slot, &status)) continue;
                if (status.queued_ms > s_worst_queued_ms) s_worst_queued_ms = status.queued_ms;
            }
        }
    }
}

static void stand_close(void) {
    for (int i = 0; i < SIDES; ++i) {
        voice_chat_close(s_sides[i].vc);
        if (s_sides[i].mic != NULL) s_sides[i].mic->ops->destroy(s_sides[i].mic);
        s_sides[i] = (side_t){0};
    }
    if (s_world.sim == NULL) return;
    coop_world_close(&s_world);
    memset(&s_world, 0, sizeof(s_world));
}

static voice_backend_t *local_push(uint8_t slot) {
    (void)slot;
    return voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_PUSH});
}
// #endregion

void setUp(void) {
    TEST_ASSERT_TRUE(audio_core_backend_init());
    (void)audio_core_backend_user_gesture();
    TEST_ASSERT_TRUE(audio_capture_begin_lockstep());
    s_worst_queued_ms = 0.0f;
}

void tearDown(void) {
    stand_close();
    (void)audio_capture_end();
    audio_core_backend_shutdown();
}

// #region speech over a rough path
/* Jitter stays under the 10 ms packet spacing: one connection does not reorder by itself, and
   the explicit reorder share stands for what does. */
static const net_link_conditions_t s_rough = {.delay_ms = 40.0f, .jitter_ms = 4.0f, .loss = 0.05f, .duplicate = 0.05f, .reorder = 0.05f, .reorder_ms = 30.0f};

/* Three speakers (the hub among them) talk in turns and over each other while one path is cut for
   half a second; returns every listener's trace folded together. */
static uint64_t rough_run(uint64_t seed) {
    stand_open(seed, &s_rough);
    stand_voice(local_push);
    for (int phase = 0; phase < 6; ++phase) {
        for (int i = 0; i < 3; ++i) s_sides[i].talking = phase == 5 || phase % 3 == i;
        if (phase == 4) net_link_sim_set_cut(s_world.sim, s_world.guest_link[2], true);
        stand_run(1.0);
        if (phase == 4) net_link_sim_set_cut(s_world.sim, s_world.guest_link[2], false);
    }
    for (int i = 0; i < SIDES; ++i) s_sides[i].talking = false;
    stand_run(1.0);
    uint64_t trace = 0;
    for (int i = 0; i < SIDES; ++i) trace = trace * 31u + s_ears[i].trace;
    return trace;
}

void test_speech_arrives_in_order_within_the_cap_and_replays_from_its_seed(void) {
    const uint64_t first = rough_run(7);
    for (int listener = 0; listener < SIDES; ++listener) {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, s_ears[listener].backwards, "a speaker's speech never plays out of order");
        for (int speaker = 0; speaker < 3; ++speaker) {
            if (speaker == listener) continue;
            const uint32_t spoken = s_sides[speaker].pushed;
            const uint32_t heard = s_ears[listener].frames[s_sides[speaker].slot];
            char message[128];
            snprintf(message, sizeof(message), "listener %d heard %u of %u frames from speaker %d", listener, heard, spoken, speaker);
            TEST_ASSERT_TRUE_MESSAGE(spoken > 50000u && heard * 5u > spoken * 2u && heard <= spoken, message);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(s_worst_queued_ms <= CAP_MS, "a feed never holds more than its cap");
    voice_chat_stats_t stats;
    voice_chat_stats(s_sides[0].vc, &stats);
    TEST_ASSERT_TRUE(stats.stale > 0u && stats.relayed > 0u && stats.relay_speakers_peak >= 2u);
    stand_close();
    (void)audio_capture_end();
    audio_core_backend_shutdown();
    TEST_ASSERT_TRUE(audio_core_backend_init());
    TEST_ASSERT_TRUE(audio_capture_begin_lockstep());
    TEST_ASSERT_TRUE_MESSAGE(rough_run(7) == first, "one seed, one trace");
}

void test_a_short_push_to_talk_tap_plays(void) {
    stand_open(11, NULL);
    stand_voice(local_push);
    stand_run(0.2);
    s_sides[1].talking = true;
    stand_run(3.0 * DT); /* 50 ms, below the 80 ms start threshold */
    s_sides[1].talking = false;
    stand_run(1.0);
    const uint8_t speaker = s_sides[1].slot;
    for (int listener = 0; listener < SIDES; ++listener) {
        if (listener == 1) continue;
        TEST_ASSERT_EQUAL_UINT32(s_sides[1].pushed, s_ears[listener].frames[speaker]);
        voice_chat_stats_t stats;
        voice_chat_stats(s_sides[listener].vc, &stats);
        TEST_ASSERT_TRUE_MESSAGE(stats.underruns >= 1u, "the tap played out to its end by the start deadline");
        voice_peer_status_t status;
        TEST_ASSERT_TRUE(voice_chat_peer_status(s_sides[listener].vc, speaker, &status));
        TEST_ASSERT_TRUE(status.queued_ms == 0.0f);
    }
}
// #endregion

// #region paint bursts beside three speakers on a limited link
/* Steam-sized packets: 100 B every 20 ms carrying slot and index, decoded to 20 ms of marked PCM. */
typedef struct steamish {
    voice_backend_t base;
    uint8_t slot;
    bool recording;
    bool hint;
    double unpacked_s;
    uint32_t waiting;
    uint32_t index;
} steamish_t;

enum { STEAMISH_BYTES = 100, STEAMISH_FRAMES = 960 };

static void steamish_record(voice_backend_t *b, bool on) { ((steamish_t *)b)->recording = on; }

static uint32_t steamish_capture(voice_backend_t *b, uint8_t *out, uint32_t capacity) {
    steamish_t *s = (steamish_t *)b;
    if (s->waiting == 0u || capacity < STEAMISH_BYTES) return 0;
    s->waiting--;
    memset(out, 0, STEAMISH_BYTES);
    out[0] = s->slot;
    out[1] = (uint8_t)s->index;
    out[2] = (uint8_t)(s->index >> 8);
    s->index++;
    return STEAMISH_BYTES;
}

static uint32_t steamish_decode(voice_backend_t *b, const uint8_t *data, uint32_t size, int16_t *pcm, uint32_t capacity) {
    (void)b;
    if (size != STEAMISH_BYTES || capacity < STEAMISH_FRAMES) return 0;
    const int16_t sample = (int16_t)(((data[0] & 7u) << 12) | (((uint32_t)data[1] | ((uint32_t)data[2] << 8)) & 0xFFFu));
    for (uint32_t i = 0; i < STEAMISH_FRAMES; ++i) pcm[i] = sample;
    return STEAMISH_FRAMES;
}

static voice_backend_status_t steamish_status(voice_backend_t *b) {
    (void)b;
    return VOICE_BACKEND_READY;
}

static void steamish_transmitting(voice_backend_t *b, bool on) { ((steamish_t *)b)->hint = on; }

static void steamish_destroy(voice_backend_t *b) { (void)b; }

static const voice_backend_ops_t s_steamish_ops = {steamish_record, steamish_capture, steamish_decode, steamish_status, NULL, steamish_transmitting, steamish_destroy, NULL};
static steamish_t s_steamish[SIDES];

static voice_backend_t *steamish_open(uint8_t slot) {
    steamish_t *s = &s_steamish[slot];
    *s = (steamish_t){.base = {&s_steamish_ops, VOICE_CODEC_PRIVATE_FIRST}, .slot = slot};
    return &s->base;
}

static void steamish_pass(double seconds) {
    for (int i = 0; i < SIDES; ++i) {
        steamish_t *s = &s_steamish[i];
        if (!s->recording) continue;
        s->unpacked_s += seconds;
        for (; s->unpacked_s >= 0.02; s->unpacked_s -= 0.02) s->waiting++;
    }
}

/* About a quarter over the average load of a guest's downlink with voice: state 18.6 KB/s, paint
   9.6 KB/s, two relayed speakers 10.6 KB/s. Below that load state is held for want of bytes. */
static const net_link_conditions_t s_limited = {.delay_ms = 30.0f, .jitter_ms = 5.0f, .rate_bytes_per_s = 48000};

/* Paint bursts and per-tick state on every path; voice from three guests when `speakers`.
   Returns the state packets the session held back (DROPPED at the send). */
static uint32_t paint_run(bool speakers, uint32_t *voice_heard) {
    stand_open(5, &s_limited);
    if (speakers) stand_voice(steamish_open);
    s_traffic.paint = true;
    for (int i = 1; i < SIDES && speakers; ++i) s_sides[i].talking = true;
    for (double t = 0.0; t < 10.0; t += DT) {
        steamish_pass(DT);
        coop_world_step(&s_world);
        TEST_ASSERT_TRUE(audio_capture_render(s_out, TICK_FRAMES));
    }
    *voice_heard = 0;
    for (int i = 0; i < SIDES && speakers; ++i) {
        for (int j = 0; j < VOICE_CHAT_PEERS_MAX; ++j) *voice_heard += s_ears[i].frames[j];
        TEST_ASSERT_EQUAL_UINT32(0, s_ears[i].backwards);
    }
    const uint32_t dropped = s_traffic.state_dropped;
    TEST_ASSERT_TRUE(s_traffic.state_sent > 2000u);
    stand_close();
    return dropped;
}

void test_paint_bursts_and_three_speakers_hold_no_more_state_than_paint_alone(void) {
    uint32_t heard = 0;
    const uint32_t paint_alone = paint_run(false, &heard);
    const uint32_t with_voice = paint_run(true, &heard);
    /* Three guests talk for 10 s: the hub hears three of them, each guest two, nine streams. */
    TEST_ASSERT_TRUE_MESSAGE(heard > (uint32_t)(0.7 * 9.0 * 9.0 * 48000.0), "nine streams of speech get through");
    char message[128];
    snprintf(message, sizeof(message), "state held: %u with voice, %u with paint alone", with_voice, paint_alone);
    TEST_ASSERT_TRUE_MESSAGE(with_voice <= paint_alone, message);
}
// #endregion

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_speech_arrives_in_order_within_the_cap_and_replays_from_its_seed);
    RUN_TEST(test_a_short_push_to_talk_tap_plays);
    RUN_TEST(test_paint_bursts_and_three_speakers_hold_no_more_state_than_paint_alone);
    return UNITY_END();
}
