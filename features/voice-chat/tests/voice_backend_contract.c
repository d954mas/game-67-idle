#include "voice_backend_contract.h"

#include <string.h>

#include "unity.h"

static voice_backend_contract_env_t s_env;
static uint8_t s_packet[VOICE_BACKEND_PACKET_MAX];
static int16_t s_pcm[VOICE_BACKEND_DECODE_FRAMES];

void voice_backend_contract_use(const voice_backend_contract_env_t *env) { s_env = *env; }

static voice_backend_t *open_backend(void) {
    voice_backend_t *backend = s_env.open(s_env.context);
    TEST_ASSERT_NOT_NULL_MESSAGE(backend, "the environment opens a backend");
    return backend;
}

/* Packets captured while speaking for `seconds`, each checked whole and decodable. */
static uint32_t capture_all(voice_backend_t *backend, double seconds, uint32_t *frames) {
    uint32_t packets = 0;
    const double step = 0.01;
    for (double passed = 0.0; passed < seconds; passed += step) {
        s_env.speak(s_env.context, backend, step);
        for (;;) {
            const uint32_t size = backend->ops->capture(backend, s_packet, sizeof(s_packet));
            if (size == 0u) break;
            TEST_ASSERT_TRUE_MESSAGE(size <= sizeof(s_packet), "a packet fits the capacity it was given");
            const uint32_t decoded = backend->ops->decode(backend, s_packet, size, s_pcm, VOICE_BACKEND_DECODE_FRAMES);
            TEST_ASSERT_TRUE_MESSAGE(decoded > 0u && decoded <= VOICE_BACKEND_DECODE_FRAMES, "an own packet decodes to mono frames");
            if (frames != NULL) *frames += decoded;
            packets++;
        }
    }
    return packets;
}

static void contract_table_is_whole_and_codec_in_range(void) {
    voice_backend_t *backend = open_backend();
    TEST_ASSERT_NOT_NULL(backend->ops);
    TEST_ASSERT_NOT_NULL(backend->ops->record);
    TEST_ASSERT_NOT_NULL(backend->ops->capture);
    TEST_ASSERT_NOT_NULL(backend->ops->decode);
    TEST_ASSERT_NOT_NULL(backend->ops->status);
    TEST_ASSERT_NOT_NULL(backend->ops->destroy);
    TEST_ASSERT_TRUE(backend->codec >= 1u && backend->codec <= VOICE_CODEC_MAX);
    const voice_backend_status_t status = backend->ops->status(backend);
    TEST_ASSERT_TRUE(status == VOICE_BACKEND_READY || status == VOICE_BACKEND_NO_MIC || status == VOICE_BACKEND_RESTRICTED);
    backend->ops->destroy(backend);
}

static void contract_nothing_is_captured_before_recording(void) {
    voice_backend_t *backend = open_backend();
    TEST_ASSERT_EQUAL_UINT32(0, capture_all(backend, s_env.settle_s, NULL));
    backend->ops->destroy(backend);
}

static void contract_recording_hands_out_whole_packets(void) {
    voice_backend_t *backend = open_backend();
    backend->ops->record(backend, true);
    uint32_t frames = 0;
    TEST_ASSERT_TRUE_MESSAGE(capture_all(backend, s_env.settle_s + 0.2, &frames) > 0u, "speaking while recording gives packets");
    TEST_ASSERT_TRUE(frames > 0u);
    backend->ops->record(backend, false);
    backend->ops->destroy(backend);
}

/* After a stop, capture answers until the tail is out and then stays quiet: the session
   decides whether the tail goes out, so it must be able to read it to the end. */
static void contract_a_stop_ends_with_its_tail(void) {
    voice_backend_t *backend = open_backend();
    backend->ops->record(backend, true);
    s_env.speak(s_env.context, backend, s_env.settle_s);
    backend->ops->record(backend, false);
    (void)capture_all(backend, s_env.tail_s > 0.0 ? s_env.tail_s : s_env.settle_s, NULL);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, capture_all(backend, s_env.settle_s, NULL), "nothing past the tail");
    backend->ops->destroy(backend);
}

static void contract_record_calls_repeat_harmlessly(void) {
    voice_backend_t *backend = open_backend();
    backend->ops->record(backend, false);
    backend->ops->record(backend, true);
    backend->ops->record(backend, true);
    TEST_ASSERT_TRUE(capture_all(backend, s_env.settle_s + 0.2, NULL) > 0u);
    backend->ops->record(backend, false);
    backend->ops->record(backend, false);
    backend->ops->destroy(backend);
}

/* Decode reads another player's untrusted bytes: it stays inside the capacity it was given. */
static void contract_decode_stays_inside_its_capacity(void) {
    voice_backend_t *backend = open_backend();
    uint32_t seed = 7u;
    for (int round = 0; round < 200; ++round) {
        const uint32_t size = 1u + (seed >> 8) % VOICE_BACKEND_PACKET_MAX;
        for (uint32_t i = 0; i < size; ++i) {
            seed = seed * 1664525u + 1013904223u;
            s_packet[i] = (uint8_t)(seed >> 24);
        }
        s_pcm[64] = 12345;
        const uint32_t frames = backend->ops->decode(backend, s_packet, size, s_pcm, 64);
        TEST_ASSERT_TRUE(frames <= 64u);
        TEST_ASSERT_EQUAL_INT16(12345, s_pcm[64]);
    }
    backend->ops->destroy(backend);
}

static void contract_optional_calls_answer(void) {
    voice_backend_t *backend = open_backend();
    if (backend->ops->blocked != NULL) (void)backend->ops->blocked(backend, 0u);
    if (backend->ops->transmitting != NULL) {
        backend->ops->transmitting(backend, true);
        backend->ops->transmitting(backend, false);
    }
    backend->ops->destroy(backend);
}

void voice_backend_contract_run_all(void) {
    RUN_TEST(contract_table_is_whole_and_codec_in_range);
    RUN_TEST(contract_nothing_is_captured_before_recording);
    RUN_TEST(contract_recording_hands_out_whole_packets);
    RUN_TEST(contract_a_stop_ends_with_its_tail);
    RUN_TEST(contract_record_calls_repeat_harmlessly);
    RUN_TEST(contract_decode_stays_inside_its_capacity);
    RUN_TEST(contract_optional_calls_answer);
}
