#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "audio_backend.h"
#include "features/audio/mic.h"

/* The no-device engine with an injected microphone: a test plays the device thread through
   audio_miniaudio_test_mic_deliver, so no real input device is ever opened. */

static int16_t s_in[AUDIO_MIC_FRAMES + 4096];
static int16_t s_out[AUDIO_MIC_FRAMES + 4096];

void setUp(void) { TEST_ASSERT_TRUE(audio_core_backend_init()); }

void tearDown(void) { audio_core_backend_shutdown(); }

static void ramp(int16_t *pcm, uint32_t from, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) pcm[i] = (int16_t)(uint16_t)(from + i);
}

static void expect_ramp(const int16_t *pcm, uint32_t from, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) TEST_ASSERT_EQUAL_INT16((int16_t)(uint16_t)(from + i), pcm[i]);
}

static void test_closed_until_opened_and_nothing_arrives(void) {
    ramp(s_in, 0, 480);
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_CLOSED, audio_mic_status());
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_deliver(s_in, 480));
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_queued());
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_read(s_out, 480));
    TEST_ASSERT_EQUAL_UINT32(0, audio_miniaudio_test_mic_opens());
}

static void test_reads_return_the_oldest_frames_in_order(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_running());
    ramp(s_in, 0, 1000);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 1000));
    TEST_ASSERT_EQUAL_UINT32(1000, audio_mic_queued());
    TEST_ASSERT_EQUAL_UINT32(480, audio_mic_read(s_out, 480));
    expect_ramp(s_out, 0, 480);
    TEST_ASSERT_EQUAL_UINT32(520, audio_mic_read(s_out, 4096));
    expect_ramp(s_out, 480, 520);
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_queued());
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_dropped());
}

static void test_the_ring_wraps_without_a_seam(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    uint32_t written = 0;
    uint32_t read = 0;
    while (written < 3u * AUDIO_MIC_FRAMES) {
        ramp(s_in, written, 4801);
        TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 4801));
        written += 4801;
        const uint32_t got = audio_mic_read(s_out, 4799);
        expect_ramp(s_out, read, got);
        read += got;
    }
    const uint32_t rest = audio_mic_read(s_out, AUDIO_MIC_FRAMES);
    expect_ramp(s_out, read, rest);
    TEST_ASSERT_EQUAL_UINT32(written, read + rest);
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_dropped());
}

static void test_a_full_ring_keeps_the_oldest_and_counts_the_rest(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    ramp(s_in, 0, AUDIO_MIC_FRAMES + 100u);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, AUDIO_MIC_FRAMES + 100u));
    TEST_ASSERT_EQUAL_UINT32(AUDIO_MIC_FRAMES, audio_mic_queued());
    TEST_ASSERT_EQUAL_UINT32(100, audio_mic_dropped());
    TEST_ASSERT_EQUAL_UINT32(AUDIO_MIC_FRAMES, audio_mic_read(s_out, AUDIO_MIC_FRAMES + 100u));
    expect_ramp(s_out, 0, AUDIO_MIC_FRAMES);
}

static void test_skip_drops_the_oldest(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    ramp(s_in, 0, 1000);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 1000));
    TEST_ASSERT_EQUAL_UINT32(600, audio_mic_skip(600));
    TEST_ASSERT_EQUAL_UINT32(400, audio_mic_read(s_out, 1000));
    expect_ramp(s_out, 600, 400);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 10));
    TEST_ASSERT_EQUAL_UINT32(10, audio_mic_skip(1000));
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_queued());
}

static void test_the_meter_reads_the_last_block_and_the_peak_since_the_last_call(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    audio_mic_meter_t meter = audio_mic_meter();
    TEST_ASSERT_EQUAL_FLOAT(0.0f, meter.rms);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, meter.peak);
    for (uint32_t i = 0; i < 480; ++i) s_in[i] = (int16_t)(i % 2u == 0u ? 16384 : -16384);
    s_in[100] = -32768;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 480));
    for (uint32_t i = 0; i < 480; ++i) s_in[i] = 8192;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 480));
    meter = audio_mic_meter();
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.25f, meter.rms);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, meter.peak);
    meter = audio_mic_meter();
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.25f, meter.rms);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, meter.peak);
    for (uint32_t i = 0; i < 480; ++i) s_in[i] = 0;
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 480));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, audio_mic_meter().rms);
}

static void test_close_keeps_the_tail_and_open_empties_it(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    ramp(s_in, 0, AUDIO_MIC_FRAMES + 10u);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, AUDIO_MIC_FRAMES + 10u));
    audio_mic_close();
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_CLOSED, audio_mic_status());
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_deliver(s_in, 480));
    TEST_ASSERT_EQUAL_UINT32(960, audio_mic_read(s_out, 960));
    expect_ramp(s_out, 0, 960);

    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_queued());
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_dropped());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, audio_mic_meter().peak);
    TEST_ASSERT_EQUAL_UINT32(2, audio_miniaudio_test_mic_opens());
}

static void test_failures_report_their_status_and_record_nothing(void) {
    audio_miniaudio_test_mic_set_devices(0);
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_NO_DEVICE, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_NO_DEVICE, audio_mic_status());
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());

    audio_miniaudio_test_mic_set_devices(2);
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_NO_DEVICE, audio_mic_open(3));
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(2));

    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_DENIED);
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_DENIED, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_DENIED, audio_mic_status());
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    ramp(s_in, 0, 480);
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_deliver(s_in, 480));
    audio_mic_close();
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_CLOSED, audio_mic_status());
}

static void test_a_device_that_stops_by_itself_reads_lost(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    ramp(s_in, 0, 480);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 480));
    audio_miniaudio_test_mic_lose();
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_LOST, audio_mic_status());
    TEST_ASSERT_EQUAL_UINT32(480, audio_mic_read(s_out, 960));
    audio_mic_close();
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
}

static void test_the_generation_moves_only_when_recording_starts(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    const uint32_t first = audio_mic_generation();
    TEST_ASSERT_NOT_EQUAL_UINT32(0, first);
    audio_mic_close();
    TEST_ASSERT_EQUAL_UINT32(first, audio_mic_generation());
    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_DENIED);
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_DENIED, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_EQUAL_UINT32(first, audio_mic_generation());
    audio_miniaudio_test_mic_set_outcome(AUDIO_MIC_RECORDING);
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_NOT_EQUAL_UINT32(first, audio_mic_generation());
}

static void test_the_listing_counts_all_and_fills_what_fits(void) {
    audio_mic_device_t devices[3];
    memset(devices, 0x5A, sizeof(devices));
    audio_miniaudio_test_mic_set_devices(3);
    TEST_ASSERT_EQUAL_UINT32(3, audio_mic_devices(NULL, 0));
    TEST_ASSERT_EQUAL_UINT32(3, audio_mic_devices(devices, 2));
    TEST_ASSERT_TRUE(devices[0].is_default);
    TEST_ASSERT_FALSE(devices[1].is_default);
    TEST_ASSERT_TRUE(devices[1].name[0] != '\0' && strlen(devices[1].name) < AUDIO_MIC_NAME_BYTES);
    TEST_ASSERT_EQUAL_HEX8(0x5A, (uint8_t)devices[2].name[0]);
    audio_miniaudio_test_mic_set_devices(AUDIO_MIC_DEVICES_MAX + 5u);
    TEST_ASSERT_EQUAL_UINT32(AUDIO_MIC_DEVICES_MAX, audio_mic_devices(NULL, 0));
}

static void test_shutdown_closes_and_without_audio_open_fails(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    ramp(s_in, 0, 480);
    TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 480));
    audio_core_backend_shutdown();
    TEST_ASSERT_FALSE(audio_miniaudio_test_mic_running());
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_CLOSED, audio_mic_status());
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_queued());
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_FAILED, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_devices(NULL, 0));
}

static void test_delivery_and_reads_allocate_nothing(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    const uint64_t before = audio_miniaudio_test_allocation_count();
    for (uint32_t i = 0; i < 200; ++i) {
        ramp(s_in, i * 480u, 480);
        TEST_ASSERT_TRUE(audio_miniaudio_test_mic_deliver(s_in, 480));
        (void)audio_mic_meter();
        TEST_ASSERT_EQUAL_UINT32(480, audio_mic_read(s_out, 480));
    }
    TEST_ASSERT_EQUAL_UINT64(before, audio_miniaudio_test_allocation_count());
}

/* The device thread for real: blocks of an odd size while the game thread reads others. */
enum { RACE_FRAMES = 2000000, RACE_BLOCK = 441 };
static atomic_bool s_race_failed;
static atomic_bool s_race_stop; /* the reader gave up: the device must not wait on it */

#if defined(_WIN32)
static DWORD WINAPI device_thread(LPVOID unused) {
#else
static void *device_thread(void *unused) {
#endif
    (void)unused;
    static int16_t block[RACE_BLOCK];
    for (uint32_t sent = 0; sent < RACE_FRAMES && !atomic_load(&s_race_stop); sent += RACE_BLOCK) {
        while (audio_mic_queued() > AUDIO_MIC_FRAMES - RACE_BLOCK && !atomic_load(&s_race_stop)) {
        }
        for (uint32_t i = 0; i < RACE_BLOCK; ++i) block[i] = (int16_t)(uint16_t)(sent + i);
        if (!audio_miniaudio_test_mic_deliver(block, RACE_BLOCK)) atomic_store(&s_race_failed, true);
    }
    return 0;
}

static void test_the_device_thread_and_reader_race_without_a_lost_frame(void) {
    TEST_ASSERT_EQUAL_INT(AUDIO_MIC_RECORDING, audio_mic_open(AUDIO_MIC_DEFAULT_DEVICE));
    atomic_store(&s_race_failed, false);
    atomic_store(&s_race_stop, false);
#if defined(_WIN32)
    HANDLE thread = CreateThread(NULL, 0, device_thread, NULL, 0, NULL);
    TEST_ASSERT_NOT_NULL(thread);
#else
    pthread_t thread;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, device_thread, NULL));
#endif
    const uint32_t total = (RACE_FRAMES + RACE_BLOCK - 1u) / RACE_BLOCK * RACE_BLOCK;
    uint32_t read = 0;
    bool in_order = true;
    while (read < total && in_order) {
        const uint32_t got = audio_mic_read(s_out, 997);
        for (uint32_t i = 0; i < got; ++i) in_order = in_order && s_out[i] == (int16_t)(uint16_t)(read + i);
        read += got;
    }
    atomic_store(&s_race_stop, true);
#if defined(_WIN32)
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
    TEST_ASSERT_TRUE(in_order);
    TEST_ASSERT_FALSE(atomic_load(&s_race_failed));
    TEST_ASSERT_EQUAL_UINT32(total, read);
    TEST_ASSERT_EQUAL_UINT32(0, audio_mic_dropped());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_closed_until_opened_and_nothing_arrives);
    RUN_TEST(test_reads_return_the_oldest_frames_in_order);
    RUN_TEST(test_the_ring_wraps_without_a_seam);
    RUN_TEST(test_a_full_ring_keeps_the_oldest_and_counts_the_rest);
    RUN_TEST(test_skip_drops_the_oldest);
    RUN_TEST(test_the_meter_reads_the_last_block_and_the_peak_since_the_last_call);
    RUN_TEST(test_close_keeps_the_tail_and_open_empties_it);
    RUN_TEST(test_failures_report_their_status_and_record_nothing);
    RUN_TEST(test_a_device_that_stops_by_itself_reads_lost);
    RUN_TEST(test_the_generation_moves_only_when_recording_starts);
    RUN_TEST(test_the_listing_counts_all_and_fills_what_fits);
    RUN_TEST(test_shutdown_closes_and_without_audio_open_fails);
    RUN_TEST(test_delivery_and_reads_allocate_nothing);
    RUN_TEST(test_the_device_thread_and_reader_race_without_a_lost_frame);
    return UNITY_END();
}
