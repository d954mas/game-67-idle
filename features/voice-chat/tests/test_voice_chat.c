#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "audio_backend.h"
#include "features/audio/capture.h"
#include "features/voice_chat/voice_backend_local.h"
#include "features/voice_chat/voice_chat.h"
#include "features/voice_chat/voice_falloff.h"
#include "voice_backend_contract.h"
#include "voice_wire.h"

/* Endpoints of one star in one process: slot 0 is the hub. Sends land in a mailbox that
   `deliver` empties, relays included, so a test reads exactly what went where. */

enum { ENDS = 3, MAIL_MAX = 512, PACKET = VOICE_LOCAL_PACKET_FRAMES };
#define STEP_S 0.01

typedef struct mail {
    uint8_t from, to;
    uint32_t size;
    uint8_t bytes[VOICE_WIRE_PACKET_MAX];
} mail_t;

typedef struct end {
    voice_chat_t *vc;
    voice_backend_t *mic;
    uint8_t slot;
} end_t;

static end_t s_ends[ENDS];
static mail_t s_mail[MAIL_MAX];
static uint32_t s_mail_count;
static uint32_t s_mail_seen; /* mail delivered since the last clear, for reading what went */
static int16_t s_pcm[48000];
static float s_out[2 * 4800];

static void mail_send(void *context, uint8_t to, const void *data, uint32_t size) {
    const end_t *from = context;
    TEST_ASSERT_TRUE(s_mail_count < MAIL_MAX && size <= VOICE_WIRE_PACKET_MAX);
    mail_t *mail = &s_mail[s_mail_count++];
    mail->from = from->slot;
    mail->to = to;
    mail->size = size;
    memcpy(mail->bytes, data, size);
}

static void deliver(void) {
    for (uint32_t i = s_mail_seen; i < s_mail_count; ++i) {
        const mail_t *mail = &s_mail[i];
        if (mail->to < ENDS && s_ends[mail->to].vc != NULL) voice_chat_receive(s_ends[mail->to].vc, mail->from, mail->bytes, mail->size);
    }
    s_mail_seen = s_mail_count;
}

static void mail_clear(void) {
    s_mail_count = 0;
    s_mail_seen = 0;
}

static uint32_t mail_to(uint8_t to) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < s_mail_count; ++i) count += s_mail[i].to == to ? 1u : 0u;
    return count;
}

enum { NO_MIC_SLOT = 0xFF };

/* `mic_slot` records from the injected microphone; every other slot speaks pushed PCM. */
static void open_star_with(uint32_t count, bool with_send, uint8_t mic_slot) {
    for (uint8_t slot = 0; slot < count; ++slot) {
        end_t *end = &s_ends[slot];
        end->slot = slot;
        end->mic = voice_backend_local_open(&(voice_backend_local_config_t){.source = slot == mic_slot ? VOICE_LOCAL_MIC : VOICE_LOCAL_PUSH});
        TEST_ASSERT_NOT_NULL(end->mic);
        end->vc = voice_chat_open(&(voice_chat_config_t){
            .backend = end->mic, .self = slot, .hub = 0, .relay = slot == 0, .send = with_send ? mail_send : NULL, .context = end});
        TEST_ASSERT_NOT_NULL(end->vc);
    }
    for (uint8_t a = 0; a < count; ++a) {
        for (uint8_t b = 0; b < count; ++b) voice_chat_peer_add(s_ends[a].vc, b, 100u + b);
    }
}

static void open_star(uint32_t count, bool with_send) { open_star_with(count, with_send, NO_MIC_SLOT); }

static void close_star(void) {
    for (uint32_t i = 0; i < ENDS; ++i) {
        voice_chat_close(s_ends[i].vc);
        if (s_ends[i].mic != NULL) s_ends[i].mic->ops->destroy(s_ends[i].mic);
        s_ends[i] = (end_t){0};
    }
}

void setUp(void) {
    TEST_ASSERT_TRUE(audio_core_backend_init());
    (void)audio_core_backend_user_gesture();
    TEST_ASSERT_TRUE(audio_capture_begin_lockstep());
    mail_clear();
}

void tearDown(void) {
    close_star();
    (void)audio_capture_end();
    audio_core_backend_shutdown();
}

static void speak(uint8_t slot, float amplitude, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) s_pcm[i] = (int16_t)(amplitude * 32767.0f);
    TEST_ASSERT_EQUAL_UINT32(frames, voice_backend_local_push(s_ends[slot].mic, s_pcm, frames));
}

static void step(void) {
    for (uint32_t i = 0; i < ENDS; ++i) voice_chat_update(s_ends[i].vc, STEP_S);
    deliver();
}

static voice_chat_stats_t stats_of(uint8_t slot) {
    voice_chat_stats_t stats;
    voice_chat_stats(s_ends[slot].vc, &stats);
    return stats;
}

static float queued_ms(uint8_t at, uint8_t peer) {
    voice_peer_status_t status;
    (void)voice_chat_peer_status(s_ends[at].vc, peer, &status);
    return status.queued_ms;
}

static uint32_t make_packet(uint8_t *out, uint8_t slot, uint16_t sequence, int16_t value) {
    voice_wire_write_header(out, slot, VOICE_CODEC_LOCAL_PCM16, sequence);
    for (uint32_t i = 0; i < PACKET; ++i) {
        out[VOICE_WIRE_HEADER + i * 2u] = (uint8_t)((uint16_t)value & 0xFFu);
        out[VOICE_WIRE_HEADER + i * 2u + 1u] = (uint8_t)((uint16_t)value >> 8);
    }
    return VOICE_WIRE_HEADER + PACKET * 2u;
}

static int16_t first_sample(const mail_t *mail) { return (int16_t)(uint16_t)(mail->bytes[4] | (mail->bytes[5] << 8)); }

// #region wire
void test_wire_reads_back_and_refuses_foreign_headers(void) {
    uint8_t packet[VOICE_WIRE_PACKET_MAX + 1] = {0};
    voice_wire_write_header(packet, 31, VOICE_CODEC_MAX, 0xFFFFu);
    voice_wire_packet_t read;
    TEST_ASSERT_TRUE(voice_wire_parse(packet, VOICE_WIRE_PACKET_MAX, &read));
    TEST_ASSERT_EQUAL_UINT8(31, read.slot);
    TEST_ASSERT_EQUAL_UINT8(VOICE_CODEC_MAX, read.codec);
    TEST_ASSERT_EQUAL_UINT16(0xFFFFu, read.sequence);
    TEST_ASSERT_EQUAL_UINT32(VOICE_WIRE_PAYLOAD_MAX, read.payload_size);
    TEST_ASSERT_FALSE(voice_wire_parse(packet, VOICE_WIRE_HEADER, &read)); /* no payload */
    TEST_ASSERT_FALSE(voice_wire_parse(packet, VOICE_WIRE_PACKET_MAX + 1u, &read));
    TEST_ASSERT_FALSE(voice_wire_parse(NULL, 10, &read));
    packet[1] |= 1u;
    TEST_ASSERT_FALSE(voice_wire_parse(packet, 10, &read)); /* reserved bits */
    voice_wire_write_header(packet, 3, 1, 0);
    packet[0] = (uint8_t)((2u << 5) | 3u);
    TEST_ASSERT_FALSE(voice_wire_parse(packet, 10, &read)); /* another version */
    voice_wire_write_header(packet, 3, 1, 0);
    voice_wire_stamp(packet, 9);
    TEST_ASSERT_TRUE(voice_wire_parse(packet, 10, &read));
    TEST_ASSERT_EQUAL_UINT8(9, read.slot);
    TEST_ASSERT_EQUAL_UINT8(1, read.codec);
}

void test_garbage_is_counted_and_never_plays(void) {
    open_star(2, true);
    uint8_t bytes[VOICE_WIRE_PACKET_MAX + 8];
    uint32_t seed = 99u;
    for (int round = 0; round < 2000; ++round) {
        seed = seed * 1664525u + 1013904223u;
        const uint32_t size = (seed >> 9) % sizeof(bytes);
        for (uint32_t i = 0; i < size; ++i) bytes[i] = (uint8_t)((seed = seed * 1664525u + 1013904223u) >> 24);
        if (size > 1u) bytes[1] &= 0xFCu; /* some pass the header and reach the checks behind it */
        voice_chat_receive(s_ends[1].vc, (uint8_t)(seed % 40u), bytes, size);
    }
    const voice_chat_stats_t stats = stats_of(1);
    TEST_ASSERT_EQUAL_UINT32(2000, stats.malformed + stats.received + stats.stale);
    TEST_ASSERT_TRUE(stats.malformed > 1900u);
    uint8_t packet[VOICE_WIRE_PACKET_MAX];
    const uint32_t size = make_packet(packet, 1, 0, 1000);
    voice_chat_receive(s_ends[1].vc, 0, packet, size); /* the guest's own slot, stamped back */
    packet[1] = (uint8_t)(VOICE_CODEC_STEAM << 2);
    voice_chat_receive(s_ends[1].vc, 0, packet, size); /* another codec */
    TEST_ASSERT_EQUAL_UINT32(stats.malformed + 2u, stats_of(1).malformed);
}
// #endregion

// #region sequence
void test_sequences_never_rewind_wrap_and_reset_on_re_add(void) {
    open_star(3, true);
    uint8_t packet[VOICE_WIRE_PACKET_MAX];
    voice_chat_t *guest = s_ends[1].vc;
    const uint16_t sequences[] = {10, 10, 9, 30010, 60000, 0xFFFFu, 0, 1, 0xFFFFu};
    const uint32_t taken[] = {1, 1, 1, 2, 3, 4, 5, 6, 6};
    for (uint32_t i = 0; i < sizeof(sequences) / sizeof(sequences[0]); ++i) {
        voice_chat_receive(guest, 0, packet, make_packet(packet, 2, sequences[i], 1000));
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(taken[i], stats_of(1).received, "a duplicate or an older packet is stale, a forward jump is taken");
    }
    TEST_ASSERT_EQUAL_UINT32(3, stats_of(1).stale);
    voice_chat_receive(guest, 2, packet, make_packet(packet, 2, 2, 1000)); /* from a guest, not the hub */
    TEST_ASSERT_EQUAL_UINT32(6, stats_of(1).received);
    voice_chat_peer_remove(guest, 2);
    voice_chat_receive(guest, 0, packet, make_packet(packet, 2, 2, 1000));
    TEST_ASSERT_EQUAL_UINT32(6, stats_of(1).received); /* nobody sits there */
    voice_chat_peer_add(guest, 2, 555);
    voice_chat_receive(guest, 0, packet, make_packet(packet, 2, 2, 1000));
    TEST_ASSERT_EQUAL_UINT32(7, stats_of(1).received);
}
// #endregion

// #region gate
void test_the_gate_opens_with_a_preroll_and_closes_after_its_hangover(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_VOICE_ACTIVATED);
    voice_chat_set_gate(guest, 0.1f);
    step();
    speak(1, 0.02f, PACKET);
    step();
    speak(1, 0.03f, PACKET);
    step();
    TEST_ASSERT_EQUAL_UINT32(0, stats_of(1).sent);
    TEST_ASSERT_FALSE(voice_chat_status(guest).transmitting);
    speak(1, 0.5f, PACKET);
    step();
    TEST_ASSERT_EQUAL_UINT32(2, stats_of(1).sent);
    TEST_ASSERT_EQUAL_INT16_MESSAGE((int16_t)(0.03f * 32767.0f), first_sample(&s_mail[0]), "the packet before the opening goes first");
    TEST_ASSERT_EQUAL_INT16((int16_t)(0.5f * 32767.0f), first_sample(&s_mail[1]));
    TEST_ASSERT_TRUE(voice_chat_status(guest).transmitting);
    TEST_ASSERT_TRUE(voice_backend_local_transmitting(s_ends[1].mic));
    for (int i = 0; i < 100; ++i) {
        speak(1, 0.08f, PACKET); /* between the close level and the open level: held open */
        step();
    }
    TEST_ASSERT_EQUAL_UINT32(102, stats_of(1).sent);
    uint32_t sent_quiet = 0;
    for (int i = 0; i < 40; ++i) {
        const uint32_t before = stats_of(1).sent;
        speak(1, 0.02f, PACKET);
        step();
        sent_quiet += stats_of(1).sent - before;
    }
    TEST_ASSERT_TRUE_MESSAGE(sent_quiet >= 28u && sent_quiet <= 30u, "the hangover is 300 ms of quiet packets");
    TEST_ASSERT_FALSE(voice_chat_status(guest).transmitting);
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));
}
// #endregion

// #region tail and hint
void test_a_push_to_talk_release_sends_the_tail(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(guest, true);
    step();
    speak(1, 0.2f, PACKET * 10u);
    step();
    TEST_ASSERT_EQUAL_UINT32(4, stats_of(1).sent); /* at most four packets per update */
    voice_chat_set_talk_held(guest, false);
    for (int i = 0; i < 5; ++i) step();
    TEST_ASSERT_EQUAL_UINT32(10, stats_of(1).sent);
    TEST_ASSERT_FALSE(voice_chat_status(guest).transmitting);
    TEST_ASSERT_FALSE(voice_chat_status(guest).recording);
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));
}

void test_off_and_a_mic_test_drop_the_tail(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(guest, true);
    step();
    speak(1, 0.2f, PACKET * 10u);
    step();
    voice_chat_set_mic_mode(guest, VOICE_MIC_OFF);
    for (int i = 0; i < 5; ++i) step();
    TEST_ASSERT_EQUAL_UINT32(4, stats_of(1).sent);
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));

    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    step();
    speak(1, 0.2f, PACKET * 10u);
    step();
    TEST_ASSERT_EQUAL_UINT32(8, stats_of(1).sent);
    voice_chat_set_mic_test(guest, true, false);
    for (int i = 0; i < 5; ++i) step();
    TEST_ASSERT_EQUAL_UINT32(8, stats_of(1).sent);
    TEST_ASSERT_TRUE(voice_chat_status(guest).recording); /* the test keeps metering */
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));
}

void test_the_platform_hint_drops_on_every_exit(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_backend_t *mic = s_ends[1].mic;
    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(guest, true);
    step();
    speak(1, 0.2f, PACKET);
    step();
    TEST_ASSERT_TRUE(voice_backend_local_transmitting(mic));
    voice_backend_local_set_status(mic, VOICE_BACKEND_RESTRICTED);
    step();
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(mic));
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_RESTRICTED, voice_chat_status(guest).mic);
    TEST_ASSERT_FALSE(voice_backend_local_recording(mic));
    voice_backend_local_set_status(mic, VOICE_BACKEND_READY);
    step();
    speak(1, 0.2f, PACKET);
    step();
    TEST_ASSERT_TRUE(voice_backend_local_transmitting(mic));
    voice_chat_close(guest); /* leaving the room while talking */
    s_ends[1].vc = NULL;
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(mic));
    TEST_ASSERT_FALSE(voice_backend_local_recording(mic));
}
// #endregion

// #region relay and receive
void test_the_hub_stamps_from_the_sender_and_never_echoes(void) {
    open_star(3, true);
    uint8_t packet[VOICE_WIRE_PACKET_MAX], kept[VOICE_WIRE_PACKET_MAX];
    const uint32_t size = make_packet(packet, 5, 0, 3000); /* the guest's own stamp is ignored */
    memcpy(kept, packet, size);
    voice_chat_receive(s_ends[0].vc, 1, packet, size);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(kept, packet, size, "the hub stamps a copy, never the bytes it was handed");
    TEST_ASSERT_EQUAL_UINT32(1, s_mail_count);
    TEST_ASSERT_EQUAL_UINT8(2, s_mail[0].to);
    TEST_ASSERT_EQUAL_UINT8(1, s_mail[0].bytes[0] & 0x1Fu);
    deliver();
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(2).received);
    TEST_ASSERT_TRUE(queued_ms(2, 1) > 0.0f);
    TEST_ASSERT_TRUE(queued_ms(0, 1) > 0.0f); /* the hub plays it too */
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(0).relayed);
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(0).relay_speakers_peak);
    voice_chat_receive(s_ends[0].vc, 2, packet, make_packet(packet, 0, 0, 3000));
    TEST_ASSERT_EQUAL_UINT32(2, stats_of(0).relay_speakers_peak);
    for (int i = 0; i < 40; ++i) step(); /* the relay window passes */
    voice_chat_receive(s_ends[0].vc, 1, packet, make_packet(packet, 0, 1, 3000));
    TEST_ASSERT_EQUAL_UINT32(2, stats_of(0).relay_speakers_peak);
}

void test_the_hubs_own_voice_reaches_every_guest(void) {
    open_star(3, true);
    voice_chat_set_mic_mode(s_ends[0].vc, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(s_ends[0].vc, true);
    step();
    speak(0, 0.2f, PACKET);
    step();
    TEST_ASSERT_EQUAL_UINT32(1, mail_to(1));
    TEST_ASSERT_EQUAL_UINT32(1, mail_to(2));
    TEST_ASSERT_EQUAL_UINT32(0, mail_to(0));
    TEST_ASSERT_TRUE(queued_ms(1, 0) > 0.0f && queued_ms(2, 0) > 0.0f);
}

void test_a_mute_drops_queued_speech_while_the_hub_still_relays(void) {
    open_star(3, true);
    uint8_t packet[VOICE_WIRE_PACKET_MAX];
    voice_chat_receive(s_ends[0].vc, 1, packet, make_packet(packet, 1, 0, 3000));
    TEST_ASSERT_TRUE(queued_ms(0, 1) > 0.0f);
    voice_chat_peer_set_muted(s_ends[0].vc, 1, true);
    TEST_ASSERT_TRUE(queued_ms(0, 1) == 0.0f);
    voice_chat_receive(s_ends[0].vc, 1, packet, make_packet(packet, 1, 1, 3000));
    TEST_ASSERT_TRUE(queued_ms(0, 1) == 0.0f);
    TEST_ASSERT_EQUAL_UINT32(2, mail_to(2));
    voice_peer_status_t status;
    TEST_ASSERT_TRUE(voice_chat_peer_status(s_ends[0].vc, 1, &status));
    TEST_ASSERT_TRUE(status.muted);
    voice_chat_peer_set_muted(s_ends[0].vc, 1, false);
    voice_chat_receive(s_ends[0].vc, 1, packet, make_packet(packet, 1, 2, 3000));
    TEST_ASSERT_TRUE(queued_ms(0, 1) > 0.0f);
}

void test_a_blocked_speaker_never_plays_and_is_asked_again(void) {
    voice_backend_t *mic = voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_PUSH});
    voice_backend_local_set_blocked(mic, 101, true);
    voice_chat_t *vc = voice_chat_open(&(voice_chat_config_t){.backend = mic, .self = 0, .relay = true});
    voice_chat_peer_add(vc, 1, 101);
    voice_peer_status_t status;
    TEST_ASSERT_TRUE(voice_chat_peer_status(vc, 1, &status));
    TEST_ASSERT_TRUE(status.blocked);
    uint8_t packet[VOICE_WIRE_PACKET_MAX];
    voice_chat_receive(vc, 1, packet, make_packet(packet, 1, 0, 3000));
    (void)voice_chat_peer_status(vc, 1, &status);
    TEST_ASSERT_TRUE(status.queued_ms == 0.0f && !status.speaking);
    voice_backend_local_set_blocked(mic, 101, false);
    for (int i = 0; i < 210; ++i) voice_chat_update(vc, STEP_S);
    voice_chat_receive(vc, 1, packet, make_packet(packet, 1, 1, 3000));
    (void)voice_chat_peer_status(vc, 1, &status);
    TEST_ASSERT_FALSE(status.blocked);
    TEST_ASSERT_TRUE(status.queued_ms > 0.0f && status.speaking);
    voice_chat_close(vc);
    mic->ops->destroy(mic);
}
// #endregion

// #region mic test and devices
void test_a_mic_test_never_sends_and_plays_back_only_when_asked(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_test(guest, true, false);
    step();
    speak(1, 0.3f, PACKET * 8u);
    step();
    step();
    TEST_ASSERT_TRUE(voice_chat_status(guest).level > 0.2f);
    TEST_ASSERT_TRUE(audio_capture_render(s_out, 4800));
    for (uint32_t i = 0; i < 2 * 4800; ++i) TEST_ASSERT_TRUE(s_out[i] == 0.0f);
    voice_chat_set_mic_test(guest, true, true);
    speak(1, 0.3f, PACKET * 8u);
    step();
    step();
    TEST_ASSERT_TRUE(audio_capture_render(s_out, 4800));
    bool heard = false;
    for (uint32_t i = 0; i < 2 * 4800; ++i) heard = heard || s_out[i] != 0.0f;
    TEST_ASSERT_TRUE_MESSAGE(heard, "hear-self plays the own voice");
    TEST_ASSERT_EQUAL_UINT32(0, stats_of(1).sent);
    TEST_ASSERT_EQUAL_UINT32(0, s_mail_count);
}

void test_without_an_audio_device_voice_still_travels(void) {
    (void)audio_capture_end();
    audio_core_backend_shutdown();
    open_star(3, true);
    voice_chat_set_mic_mode(s_ends[1].vc, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(s_ends[1].vc, true);
    step();
    speak(1, 0.2f, PACKET * 3u);
    step();
    TEST_ASSERT_EQUAL_UINT32(3, stats_of(1).sent);
    TEST_ASSERT_EQUAL_UINT32(3, stats_of(0).relayed);
    TEST_ASSERT_EQUAL_UINT32(3, stats_of(2).received);
    TEST_ASSERT_TRUE(queued_ms(2, 1) == 0.0f);
    close_star();
    TEST_ASSERT_TRUE(audio_core_backend_init());
    TEST_ASSERT_TRUE(audio_capture_begin_lockstep());
}

void test_bad_configs_and_empty_slots_are_refused(void) {
    voice_backend_t *mic = voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_PUSH});
    TEST_ASSERT_NULL(voice_chat_open(NULL));
    TEST_ASSERT_NULL(voice_chat_open(&(voice_chat_config_t){.backend = NULL}));
    TEST_ASSERT_NULL(voice_chat_open(&(voice_chat_config_t){.backend = mic, .self = VOICE_CHAT_PEERS_MAX, .relay = true}));
    TEST_ASSERT_NULL(voice_chat_open(&(voice_chat_config_t){.backend = mic, .self = 1, .hub = 1}));
    TEST_ASSERT_NULL(voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_LOOP}));
    voice_chat_t *vc = voice_chat_open(&(voice_chat_config_t){.backend = mic, .self = 1, .hub = 0});
    voice_peer_status_t status = {.present = true};
    TEST_ASSERT_FALSE(voice_chat_peer_status(vc, 3, &status));
    TEST_ASSERT_FALSE(status.present);
    TEST_ASSERT_FALSE(voice_chat_peer_status(vc, VOICE_CHAT_PEERS_MAX, &status));
    voice_chat_peer_add(vc, 1, 7); /* its own slot */
    TEST_ASSERT_FALSE(voice_chat_peer_status(vc, 1, &status));
    voice_chat_close(vc);
    voice_chat_close(NULL);
    voice_chat_update(NULL, 1.0);
    mic->ops->destroy(mic);
}
// #endregion

// #region transitions
void test_a_mic_test_packet_never_goes_out_as_the_pre_roll(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_VOICE_ACTIVATED);
    voice_chat_set_gate(guest, 0.1f);
    voice_chat_set_mic_test(guest, true, false);
    step();
    speak(1, 0.03f, PACKET);
    step();
    voice_chat_set_mic_test(guest, false, false); /* recording goes on: voice activation still wants it */
    speak(1, 0.5f, PACKET);
    step();
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(1).sent);
    TEST_ASSERT_EQUAL_INT16((int16_t)(0.5f * 32767.0f), first_sample(&s_mail[0]));
}

void test_audio_queued_across_a_mic_test_edge_never_goes_out(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(guest, true);
    step();
    speak(1, 0.2f, PACKET);
    step();
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(1).sent);
    voice_chat_set_mic_test(guest, true, false); /* opened while still holding the key */
    speak(1, 0.4f, PACKET * 10u);
    step();
    voice_chat_set_talk_held(guest, false);
    voice_chat_set_mic_test(guest, false, false);
    for (int i = 0; i < 10; ++i) step();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, stats_of(1).sent, "test audio is no push-to-talk tail");
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));

    voice_chat_set_mic_mode(guest, VOICE_MIC_VOICE_ACTIVATED);
    voice_chat_set_gate(guest, 0.1f);
    voice_chat_set_mic_test(guest, true, false);
    step();
    speak(1, 0.5f, PACKET * 10u);
    step();
    voice_chat_set_mic_test(guest, false, false); /* recording goes on: voice activation still wants it */
    for (int i = 0; i < 10; ++i) step();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, stats_of(1).sent, "loud test audio still queued never opens the gate");

    speak(1, 0.5f, PACKET * 10u);
    step();
    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(guest, true);
    for (int i = 0; i < 10; ++i) step();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(5, stats_of(1).sent, "a mode change drops what the old mode queued");
}

/* Steam hands out nothing while the player is silent: the session's clock, not packets, ends speech. */
void test_silence_without_packets_ends_transmitting_and_empties_the_meter(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_VOICE_ACTIVATED);
    voice_chat_set_gate(guest, 0.1f);
    step();
    speak(1, 0.5f, PACKET);
    step();
    TEST_ASSERT_TRUE(voice_chat_status(guest).transmitting);
    TEST_ASSERT_TRUE(voice_chat_status(guest).level > 0.4f);
    for (int i = 0; i < 20; ++i) step();
    TEST_ASSERT_TRUE_MESSAGE(voice_chat_status(guest).transmitting, "a short gap is inside the hangover");
    for (int i = 0; i < 15; ++i) step();
    TEST_ASSERT_FALSE(voice_chat_status(guest).transmitting);
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));
    TEST_ASSERT_TRUE(voice_chat_status(guest).level == 0.0f);
    TEST_ASSERT_TRUE(voice_chat_status(guest).recording);
    speak(1, 0.5f, PACKET);
    step();
    TEST_ASSERT_TRUE(voice_chat_status(guest).transmitting);

    voice_chat_set_mic_test(guest, true, false);
    step();
    speak(1, 0.5f, PACKET);
    step();
    TEST_ASSERT_TRUE(voice_chat_status(guest).level > 0.4f);
    for (int i = 0; i < 35; ++i) step();
    TEST_ASSERT_TRUE_MESSAGE(voice_chat_status(guest).level == 0.0f, "the mic-test meter falls in silence");
}

void test_mute_and_block_keep_the_sequence_while_present(void) {
    open_star(3, true);
    uint8_t packet[VOICE_WIRE_PACKET_MAX];
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_receive(guest, 0, packet, make_packet(packet, 2, 100, 1000));
    voice_chat_peer_set_muted(guest, 2, true);
    voice_chat_peer_set_muted(guest, 2, false);
    voice_chat_receive(guest, 0, packet, make_packet(packet, 2, 99, 1000));
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(1).received);
    TEST_ASSERT_EQUAL_UINT32(1, stats_of(1).stale);

    voice_chat_t *hub = s_ends[0].vc;
    voice_chat_receive(hub, 1, packet, make_packet(packet, 1, 50, 1000));
    const uint32_t relayed = stats_of(0).relayed;
    voice_backend_local_set_blocked(s_ends[0].mic, 101, true);
    for (int i = 0; i < 210; ++i) voice_chat_update(hub, STEP_S);
    voice_peer_status_t status;
    TEST_ASSERT_TRUE(voice_chat_peer_status(hub, 1, &status) && status.blocked);
    voice_chat_receive(hub, 1, packet, make_packet(packet, 1, 49, 1000));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(relayed, stats_of(0).relayed, "an old packet is not relayed again after a block");
}

void test_a_push_to_talk_tap_released_before_its_first_packet_still_goes_out(void) {
    open_star(2, true);
    voice_chat_t *guest = s_ends[1].vc;
    voice_chat_set_mic_mode(guest, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(guest, true);
    step(); /* recording starts; the microphone has nothing yet */
    speak(1, 0.2f, PACKET * 2u);
    voice_chat_set_talk_held(guest, false);
    for (int i = 0; i < 3; ++i) step();
    TEST_ASSERT_EQUAL_UINT32(2, stats_of(1).sent);
    TEST_ASSERT_FALSE(voice_backend_local_transmitting(s_ends[1].mic));
}

/* A stop whose tail comes a few captures late, as Steam's does: empty answers until it comes. */
typedef struct late_tail {
    voice_backend_t base;
    voice_backend_t *inner;
    uint32_t lag;
    bool pending;
} late_tail_t;

static void late_record(voice_backend_t *b, bool on) {
    late_tail_t *late = (late_tail_t *)b;
    late->inner->ops->record(late->inner, on);
    late->pending = !on;
}

static uint32_t late_capture(voice_backend_t *b, uint8_t *out, uint32_t capacity) {
    late_tail_t *late = (late_tail_t *)b;
    if (!late->pending) return late->inner->ops->capture(late->inner, out, capacity);
    if (late->lag > 0u) {
        late->lag--;
        return 0;
    }
    const uint32_t size = late->inner->ops->capture(late->inner, out, capacity);
    late->pending = size != 0u;
    return size;
}

static uint32_t late_decode(voice_backend_t *b, const uint8_t *data, uint32_t size, int16_t *pcm, uint32_t capacity) {
    late_tail_t *late = (late_tail_t *)b;
    return late->inner->ops->decode(late->inner, data, size, pcm, capacity);
}

static voice_backend_status_t late_status(voice_backend_t *b) { return ((late_tail_t *)b)->inner->ops->status(((late_tail_t *)b)->inner); }

static void late_destroy(voice_backend_t *b) { (void)b; }

static bool late_pending(voice_backend_t *b) { return ((late_tail_t *)b)->pending; }

static const voice_backend_ops_t s_late_ops = {late_record, late_capture, late_decode, late_status, NULL, NULL, late_destroy, late_pending};

void test_a_late_tail_is_waited_for_and_a_stuck_one_is_not(void) {
    voice_backend_t *mic = voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_PUSH});
    late_tail_t late = {{&s_late_ops, VOICE_CODEC_LOCAL_PCM16}, mic, 0, false};
    s_ends[1] = (end_t){NULL, mic, 1};
    s_ends[1].vc = voice_chat_open(&(voice_chat_config_t){.backend = &late.base, .self = 1, .hub = 0, .send = mail_send, .context = &s_ends[1]});
    voice_chat_t *vc = s_ends[1].vc;
    voice_chat_set_mic_mode(vc, VOICE_MIC_PUSH_TO_TALK);
    voice_chat_set_talk_held(vc, true);
    voice_chat_update(vc, STEP_S);
    speak(1, 0.2f, PACKET * 3u);
    late.lag = 3;
    voice_chat_set_talk_held(vc, false);
    for (int i = 0; i < 3; ++i) voice_chat_update(vc, STEP_S);
    TEST_ASSERT_EQUAL_UINT32(0, stats_of(1).sent);
    TEST_ASSERT_TRUE_MESSAGE(voice_chat_status(vc).recording, "still waiting for the tail");
    for (int i = 0; i < 3; ++i) voice_chat_update(vc, STEP_S);
    TEST_ASSERT_EQUAL_UINT32(3, stats_of(1).sent);
    TEST_ASSERT_FALSE(voice_chat_status(vc).recording);

    voice_chat_set_talk_held(vc, true);
    voice_chat_update(vc, STEP_S);
    late.lag = 1000000u; /* a tail that never ends */
    voice_chat_set_talk_held(vc, false);
    for (int i = 0; i < 90; ++i) voice_chat_update(vc, STEP_S);
    TEST_ASSERT_TRUE(voice_chat_status(vc).recording);
    for (int i = 0; i < 20; ++i) voice_chat_update(vc, STEP_S);
    TEST_ASSERT_FALSE_MESSAGE(voice_chat_status(vc).recording, "a tail is waited for one second at most");
    voice_chat_close(vc); /* before `late` leaves scope */
    s_ends[1].vc = NULL;
}
// #endregion

// #region falloff
void test_falloff_falls_monotonically_inside_its_floor_and_pans_by_side(void) {
    const voice_falloff_t curve = {8.0f, 40.0f, 0.3f, 2.0f, 0.6f, false};
    const float right[3] = {1.0f, 0.0f, 0.0f};
    float last = 2.0f;
    for (float d = 0.0f; d <= 60.0f; d += 0.5f) {
        const float to[3] = {0.0f, 0.0f, -d};
        float gain, pan;
        voice_falloff_eval(&curve, to, right, &gain, &pan);
        TEST_ASSERT_TRUE(gain <= last && gain >= 0.3f - 1e-6f && gain <= 1.0f && !isnan(gain));
        TEST_ASSERT_TRUE(fabsf(pan) < 1e-6f); /* straight ahead */
        last = gain;
    }
    float gain, pan;
    voice_falloff_eval(&curve, (const float[3]){5.0f, 0.0f, 0.0f}, right, &gain, &pan);
    TEST_ASSERT_TRUE(gain == 1.0f && pan > 0.59f && pan <= 0.6f);
    voice_falloff_eval(&curve, (const float[3]){-1.0f, 0.0f, 0.0f}, right, &gain, &pan);
    TEST_ASSERT_TRUE(pan < -0.29f && pan > -0.31f); /* half the reach at half the pan distance */
    voice_falloff_eval(&curve, (const float[3]){0.0f, 0.0f, 0.0f}, right, &gain, &pan);
    TEST_ASSERT_TRUE(gain == 1.0f && pan == 0.0f);
    voice_falloff_eval(&curve, (const float[3]){NAN, 0.0f, 0.0f}, right, &gain, &pan);
    TEST_ASSERT_TRUE(gain == 1.0f && pan == 0.0f);
    const voice_falloff_t flat = {8.0f, 40.0f, 0.3f, 2.0f, 0.6f, true};
    voice_falloff_eval(&flat, (const float[3]){30.0f, 0.0f, 0.0f}, right, &gain, &pan);
    TEST_ASSERT_TRUE(gain == 1.0f && pan == 0.0f);
}
// #endregion

// #region the microphone source
static void mic_say(int16_t value, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) s_pcm[i] = value;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, frames));
}

static uint32_t frames_sent_by(uint8_t slot, int16_t value) {
    uint32_t frames = 0;
    for (uint32_t i = 0; i < s_mail_count; ++i) {
        const mail_t *mail = &s_mail[i];
        if (mail->from != slot) continue;
        for (uint32_t at = VOICE_WIRE_HEADER; at + 1u < mail->size; at += 2u) {
            TEST_ASSERT_EQUAL_INT16(value, (int16_t)(uint16_t)(mail->bytes[at] | (mail->bytes[at + 1u] << 8)));
            frames++;
        }
    }
    return frames;
}

static void test_push_to_talk_opens_the_microphone_only_while_held(void) {
    open_star_with(2, true, 1);
    voice_chat_set_mic_mode(s_ends[1].vc, VOICE_MIC_PUSH_TO_TALK);
    step();
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_EQUAL_UINT32(0, audio_miniaudio_test_mic_opens());

    voice_chat_set_talk_held(s_ends[1].vc, true);
    step();
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_running());
    mic_say(9000, 2u * PACKET + 40u);
    step();
    TEST_ASSERT_EQUAL_UINT32(2u * PACKET, frames_sent_by(1, 9000));

    voice_chat_set_talk_held(s_ends[1].vc, false);
    step();
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_EQUAL_UINT32(2u * PACKET + 40u, frames_sent_by(1, 9000)); /* the tail, short packet included */
    TEST_ASSERT_EQUAL_UINT32(1, audio_miniaudio_test_mic_opens());
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_READY, voice_chat_status(s_ends[1].vc).mic);
}

static void test_a_missing_or_lost_microphone_reads_unavailable_until_one_is_back(void) {
    audio_miniaudio_test_mic_set_devices(0);
    open_star_with(2, true, 1);
    voice_chat_set_mic_mode(s_ends[1].vc, VOICE_MIC_VOICE_ACTIVATED);
    step();
    step();
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_UNAVAILABLE, voice_chat_status(s_ends[1].vc).mic);
    TEST_ASSERT_FALSE(voice_chat_status(s_ends[1].vc).recording);
    voice_backend_local_advance(s_ends[1].mic, 2.0);
    step();
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_UNAVAILABLE, voice_chat_status(s_ends[1].vc).mic); /* still none listed */

    audio_miniaudio_test_mic_set_devices(1);
    step();
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running()); /* not before the retry is due */
    voice_backend_local_advance(s_ends[1].mic, 2.0);
    step();
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_READY, voice_chat_status(s_ends[1].vc).mic);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_running());

    audio_miniaudio_test_mic_lose();
    step();
    step();
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_UNAVAILABLE, voice_chat_status(s_ends[1].vc).mic);
    voice_backend_local_advance(s_ends[1].mic, 2.0);
    step();
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_EQUAL_UINT32(2, audio_miniaudio_test_mic_opens());
}

static void test_a_refused_microphone_stays_unavailable_and_is_never_reopened(void) {
    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_DENIED);
    open_star_with(2, true, 1);
    voice_chat_set_mic_mode(s_ends[1].vc, VOICE_MIC_VOICE_ACTIVATED);
    step();
    step();
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_UNAVAILABLE, voice_chat_status(s_ends[1].vc).mic);
    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_RECORDING);
    voice_backend_local_advance(s_ends[1].mic, 10.0);
    step();
    TEST_ASSERT_EQUAL_INT(VOICE_MIC_UNAVAILABLE, voice_chat_status(s_ends[1].vc).mic);
    TEST_ASSERT_EQUAL_UINT32(0, audio_miniaudio_test_mic_opens());
}

static void test_a_microphone_backlog_keeps_only_the_newest_200_ms(void) {
    voice_backend_t *mic = voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_MIC});
    TEST_ASSERT_NOT_NULL(mic);
    mic->ops->record(mic, true);
    for (uint32_t i = 0; i < 48000u; ++i) s_pcm[i] = (int16_t)(i / PACKET);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 48000u));
    uint8_t packet[VOICE_BACKEND_PACKET_MAX];
    uint32_t packets = 0;
    for (uint32_t size; (size = mic->ops->capture(mic, packet, sizeof(packet))) != 0u; ++packets) {
        TEST_ASSERT_EQUAL_UINT32(PACKET * 2u, size);
        TEST_ASSERT_EQUAL_INT16((int16_t)(80u + packets), (int16_t)(uint16_t)(packet[0] | (packet[1] << 8)));
    }
    TEST_ASSERT_EQUAL_UINT32(20, packets); /* 9600 frames */
    mic->ops->destroy(mic);
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running()); /* destroy closes it */
}

static voice_backend_t *mic_backend(uint32_t device) {
    voice_backend_t *mic = voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_MIC, .mic_device = device});
    TEST_ASSERT_NOT_NULL(mic);
    return mic;
}

/* Packets until capture runs dry; `first` gets the first sample of the first one. */
static uint32_t drain_packets(voice_backend_t *mic, int16_t *first) {
    uint8_t packet[VOICE_BACKEND_PACKET_MAX];
    uint32_t packets = 0;
    for (uint32_t size; (size = mic->ops->capture(mic, packet, sizeof(packet))) != 0u; ++packets) {
        if (packets == 0u && first != NULL) *first = (int16_t)(uint16_t)(packet[0] | (packet[1] << 8));
    }
    return packets;
}

static void test_speech_queued_before_an_overflow_is_dropped_as_stale(void) {
    voice_backend_t *mic = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    mic->ops->record(mic, true);
    for (uint32_t i = 0; i < 48000u; ++i) s_pcm[i] = 1;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 48000u));
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 48000u)); /* the game stalled: the ring overflowed */
    for (uint32_t i = 0; i < 960u; ++i) s_pcm[i] = 2;
    int16_t first = 0;
    TEST_ASSERT_EQUAL_UINT32(0, drain_packets(mic, &first)); /* everything queued is older than the drop */
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 960u));
    TEST_ASSERT_EQUAL_UINT32(2, drain_packets(mic, &first));
    TEST_ASSERT_EQUAL_INT16(2, first);
    mic->ops->destroy(mic);
}

static void test_a_stopped_tail_keeps_only_the_newest_200_ms(void) {
    voice_backend_t *mic = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    mic->ops->record(mic, true);
    for (uint32_t i = 0; i < 48000u; ++i) s_pcm[i] = (int16_t)(i / PACKET);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 48000u));
    mic->ops->record(mic, false);
    int16_t first = 0;
    TEST_ASSERT_EQUAL_UINT32(20, drain_packets(mic, &first));
    TEST_ASSERT_EQUAL_INT16(80, first);
    mic->ops->destroy(mic);
}

static void test_a_backend_never_hands_out_audio_it_did_not_record(void) {
    voice_backend_t *earlier = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    earlier->ops->record(earlier, true);
    for (uint32_t i = 0; i < 960u; ++i) s_pcm[i] = 5;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 960u));
    earlier->ops->destroy(earlier); /* its tail stays in the shared ring */
    voice_backend_t *mic = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    TEST_ASSERT_EQUAL_UINT32(0, drain_packets(mic, NULL));
    mic->ops->destroy(mic);
}

static void test_a_stopped_tail_is_gone_once_another_backend_reopens_the_microphone(void) {
    voice_backend_t *a = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    voice_backend_t *b = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    a->ops->record(a, true);
    for (uint32_t i = 0; i < 960u; ++i) s_pcm[i] = 1;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 960u));
    a->ops->record(a, false); /* a's tail waits in the shared ring */
    b->ops->record(b, true);
    for (uint32_t i = 0; i < 960u; ++i) s_pcm[i] = 2;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_pcm, 960u));
    TEST_ASSERT_EQUAL_UINT32(0, drain_packets(a, NULL)); /* b's speech is not a's tail */
    int16_t first = 0;
    TEST_ASSERT_EQUAL_UINT32(2, drain_packets(b, &first));
    TEST_ASSERT_EQUAL_INT16(2, first);
    b->ops->record(b, false);
    a->ops->destroy(a);
    b->ops->destroy(b);
}

static void test_record_never_reopens_a_failed_microphone_before_its_retry(void) {
    voice_backend_t *mic = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_DENIED);
    mic->ops->record(mic, true);
    mic->ops->record(mic, false);
    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_RECORDING);
    mic->ops->record(mic, true);
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_NO_MIC, mic->ops->status(mic));
    mic->ops->record(mic, false);
    mic->ops->destroy(mic);

    mic = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    audio_miniaudio_test_mic_set_devices(0);
    mic->ops->record(mic, true);
    mic->ops->record(mic, false);
    audio_miniaudio_test_mic_set_devices(1);
    mic->ops->record(mic, true); /* the retry is not due */
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    mic->ops->record(mic, false);
    voice_backend_local_advance(mic, 2.0);
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_READY, mic->ops->status(mic));
    mic->ops->record(mic, true);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_READY, mic->ops->status(mic));
    mic->ops->destroy(mic);
}

static void test_a_chosen_device_is_looked_for_itself_not_any_device(void) {
    audio_miniaudio_test_mic_set_devices(1);
    voice_backend_t *mic = mic_backend(2);
    mic->ops->record(mic, true);
    mic->ops->record(mic, false);
    voice_backend_local_advance(mic, 2.0);
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_NO_MIC, mic->ops->status(mic)); /* only device 1 is listed */
    audio_miniaudio_test_mic_set_devices(2);
    voice_backend_local_advance(mic, 2.0);
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_READY, mic->ops->status(mic));
    mic->ops->destroy(mic);
}

static void test_a_microphone_closed_under_a_recording_backend_reads_unavailable(void) {
    voice_backend_t *mic = mic_backend(AUDIO_MIC_DEFAULT_DEVICE);
    mic->ops->record(mic, true);
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_READY, mic->ops->status(mic));
    audio_mic_close(); /* someone else, or an audio restart */
    TEST_ASSERT_EQUAL_INT(VOICE_BACKEND_NO_MIC, mic->ops->status(mic));
    mic->ops->record(mic, false);
    mic->ops->destroy(mic);
}
// #endregion

// #region contract on the local backend
static const int16_t s_clip[2400] = {1000, -1000, 2000};

static voice_backend_t *local_open(void *context) {
    (void)context;
    return voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_LOOP, .loop = s_clip, .loop_frames = 2400});
}

static void local_speak(void *context, voice_backend_t *backend, double seconds) {
    (void)context;
    voice_backend_local_advance(backend, seconds);
}

static voice_backend_t *mic_open(void *context) {
    (void)context;
    return voice_backend_local_open(&(voice_backend_local_config_t){.source = VOICE_LOCAL_MIC});
}

/* The injected device delivers while open; closed, the sound goes nowhere, as a real one's does. */
static void mic_speak(void *context, voice_backend_t *backend, double seconds) {
    (void)context;
    const uint32_t frames = (uint32_t)(seconds * 48000.0 + 0.5);
    for (uint32_t i = 0; i < frames; ++i) s_pcm[i] = (int16_t)(i % 2u == 0u ? 3000 : -3000);
    (void)audio_miniaudio_test_mic_deliver(s_pcm, frames);
    voice_backend_local_advance(backend, seconds);
}
// #endregion

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_wire_reads_back_and_refuses_foreign_headers);
    RUN_TEST(test_garbage_is_counted_and_never_plays);
    RUN_TEST(test_sequences_never_rewind_wrap_and_reset_on_re_add);
    RUN_TEST(test_the_gate_opens_with_a_preroll_and_closes_after_its_hangover);
    RUN_TEST(test_a_push_to_talk_release_sends_the_tail);
    RUN_TEST(test_off_and_a_mic_test_drop_the_tail);
    RUN_TEST(test_the_platform_hint_drops_on_every_exit);
    RUN_TEST(test_the_hub_stamps_from_the_sender_and_never_echoes);
    RUN_TEST(test_the_hubs_own_voice_reaches_every_guest);
    RUN_TEST(test_a_mute_drops_queued_speech_while_the_hub_still_relays);
    RUN_TEST(test_a_blocked_speaker_never_plays_and_is_asked_again);
    RUN_TEST(test_a_mic_test_never_sends_and_plays_back_only_when_asked);
    RUN_TEST(test_without_an_audio_device_voice_still_travels);
    RUN_TEST(test_bad_configs_and_empty_slots_are_refused);
    RUN_TEST(test_a_mic_test_packet_never_goes_out_as_the_pre_roll);
    RUN_TEST(test_audio_queued_across_a_mic_test_edge_never_goes_out);
    RUN_TEST(test_silence_without_packets_ends_transmitting_and_empties_the_meter);
    RUN_TEST(test_mute_and_block_keep_the_sequence_while_present);
    RUN_TEST(test_a_push_to_talk_tap_released_before_its_first_packet_still_goes_out);
    RUN_TEST(test_a_late_tail_is_waited_for_and_a_stuck_one_is_not);
    RUN_TEST(test_falloff_falls_monotonically_inside_its_floor_and_pans_by_side);
    RUN_TEST(test_push_to_talk_opens_the_microphone_only_while_held);
    RUN_TEST(test_a_missing_or_lost_microphone_reads_unavailable_until_one_is_back);
    RUN_TEST(test_a_refused_microphone_stays_unavailable_and_is_never_reopened);
    RUN_TEST(test_a_microphone_backlog_keeps_only_the_newest_200_ms);
    RUN_TEST(test_speech_queued_before_an_overflow_is_dropped_as_stale);
    RUN_TEST(test_a_stopped_tail_keeps_only_the_newest_200_ms);
    RUN_TEST(test_a_backend_never_hands_out_audio_it_did_not_record);
    RUN_TEST(test_a_stopped_tail_is_gone_once_another_backend_reopens_the_microphone);
    RUN_TEST(test_record_never_reopens_a_failed_microphone_before_its_retry);
    RUN_TEST(test_a_chosen_device_is_looked_for_itself_not_any_device);
    RUN_TEST(test_a_microphone_closed_under_a_recording_backend_reads_unavailable);
    voice_backend_contract_use(&(voice_backend_contract_env_t){.open = local_open, .speak = local_speak, .settle_s = 0.05});
    voice_backend_contract_run_all();
    voice_backend_contract_use(&(voice_backend_contract_env_t){.open = mic_open, .speak = mic_speak, .settle_s = 0.05});
    voice_backend_contract_run_all();
    return UNITY_END();
}
