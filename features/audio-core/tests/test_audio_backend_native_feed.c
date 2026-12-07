#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "audio_backend.h"
#include "features/audio/capture.h"
#include "features/audio/feed.h"

/* The no-device engine, mixed on this thread through lockstep capture: what a test renders is the
   post-mix stereo the device would play. */

/* The engine pulls a source in reads of up to 512 frames, so feed timing moves in those steps. */
enum { BLOCK = 512, DC = 16384 }; /* DC reads 0.5 */

static float s_out[2 * 48000];
static int16_t s_pcm[AUDIO_FEED_FRAMES + 4096];

void setUp(void) {
    TEST_ASSERT_TRUE(audio_core_backend_init());
    (void)audio_core_backend_user_gesture();
    TEST_ASSERT_TRUE(audio_capture_begin_lockstep());
}

void tearDown(void) {
    (void)audio_capture_end();
    audio_core_backend_shutdown();
}

static void fill(int16_t value, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) s_pcm[i] = value;
}

static audio_feed_t open_feed(uint32_t start, uint32_t max) {
    audio_feed_t feed = audio_feed_open(&(audio_feed_config_t){.start_frames = start, .max_frames = max});
    TEST_ASSERT_NOT_EQUAL_UINT32(0, feed.value);
    return feed;
}

/* Renders `frames` in blocks; returns the index of the first frame with sound, or -1. */
static int render(uint32_t frames) {
    TEST_ASSERT_TRUE(frames <= 48000u);
    int first = -1;
    for (uint32_t done = 0; done < frames; done += BLOCK) {
        const uint32_t n = frames - done < BLOCK ? frames - done : BLOCK;
        TEST_ASSERT_TRUE(audio_capture_render(s_out + done * 2u, n));
    }
    for (uint32_t i = 0; i < frames && first < 0; ++i) {
        if (s_out[i * 2u] != 0.0f || s_out[i * 2u + 1u] != 0.0f) first = (int)i;
    }
    return first;
}

static uint32_t sounding(uint32_t frames) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < frames; ++i) count += s_out[i * 2u] != 0.0f ? 1u : 0u;
    return count;
}

void test_a_feed_starts_at_its_threshold(void) {
    audio_feed_t feed = open_feed(2048, 4800);
    fill(DC, 2048);
    TEST_ASSERT_EQUAL_UINT32(2047, audio_feed_write(feed, s_pcm, 2047));
    TEST_ASSERT_EQUAL_INT(-1, render(BLOCK));
    TEST_ASSERT_EQUAL_UINT32(2047, audio_feed_queued(feed));
    TEST_ASSERT_EQUAL_UINT32(1, audio_feed_write(feed, s_pcm, 1));
    TEST_ASSERT_EQUAL_INT(0, render(BLOCK));
    TEST_ASSERT_EQUAL_UINT32(2048 - BLOCK, audio_feed_queued(feed));
}

void test_a_tail_shorter_than_the_start_plays_out_by_the_deadline(void) {
    audio_feed_t feed = open_feed(3840, 12000);
    fill(DC, 480);
    TEST_ASSERT_EQUAL_UINT32(480, audio_feed_write(feed, s_pcm, 480));
    const int first = render(6000);
    TEST_ASSERT_TRUE_MESSAGE(first >= 3840 && first <= 3840 + BLOCK, "the deadline is the start threshold's worth of output");
    TEST_ASSERT_EQUAL_UINT32(480, sounding(6000));
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_queued(feed));
}

void test_a_dry_feed_fades_counts_and_waits_again(void) {
    audio_feed_t feed = open_feed(480, 4800);
    fill(DC, 960);
    audio_feed_write(feed, s_pcm, 960);
    TEST_ASSERT_EQUAL_INT(0, render(2400));
    TEST_ASSERT_EQUAL_UINT32(960, sounding(2400));
    /* The last frames fade towards silence instead of stopping on a step. */
    TEST_ASSERT_TRUE(s_out[959 * 2u] < 0.05f && s_out[959 * 2u] > 0.0f);
    TEST_ASSERT_TRUE(s_out[700 * 2u] > 0.45f);
    TEST_ASSERT_EQUAL_UINT32(1, audio_feed_underruns(feed));
    audio_feed_write(feed, s_pcm, 240);
    TEST_ASSERT_EQUAL_INT(-1, render(BLOCK)); /* waiting again: below the threshold */
    const int first = render(2400);
    TEST_ASSERT_TRUE(first >= 0 && first <= 480);
    TEST_ASSERT_EQUAL_UINT32(2, audio_feed_underruns(feed));
}

void test_a_queue_past_the_cap_skips_to_the_start(void) {
    audio_feed_t feed = open_feed(1024, 2048);
    fill(1000, 4000);
    TEST_ASSERT_EQUAL_UINT32(4000, audio_feed_write(feed, s_pcm, 4000));
    fill(-2000, 1024);
    TEST_ASSERT_EQUAL_UINT32(1024, audio_feed_write(feed, s_pcm, 1024));
    render(BLOCK);
    TEST_ASSERT_EQUAL_UINT32(1024 - BLOCK, audio_feed_queued(feed));
    render(2048);
    for (uint32_t i = 0; i < 2048; ++i) TEST_ASSERT_TRUE(s_out[i * 2u] <= 0.0f); /* only the newest frames played */
    TEST_ASSERT_EQUAL_UINT32(1024 - BLOCK, sounding(2048));
}

void test_a_clear_drops_exactly_what_was_written_before_it(void) {
    audio_feed_t feed = open_feed(240, 9600);
    fill(1000, 4800);
    audio_feed_write(feed, s_pcm, 4800);
    audio_feed_clear(feed);
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_queued(feed));
    fill(-2000, 480);
    audio_feed_write(feed, s_pcm, 480);
    TEST_ASSERT_EQUAL_UINT32(480, audio_feed_queued(feed));
    render(2400);
    for (uint32_t i = 0; i < 2400; ++i) TEST_ASSERT_TRUE(s_out[i * 2u] <= 0.0f);
    TEST_ASSERT_EQUAL_UINT32(480, sounding(2400));
}

void test_gain_and_pan_ramp_in_the_rendered_channels(void) {
    audio_feed_t feed = open_feed(240, 16000);
    fill(DC, 12000);
    audio_feed_write(feed, s_pcm, 12000);
    render(960);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.5f, s_out[959 * 2u]);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.5f, s_out[959 * 2u + 1u]);
    const float before_l = s_out[959 * 2u];
    audio_feed_set_pan(feed, 0.6f);
    audio_feed_set_gain(feed, 2.0f);
    render(960);
    /* No step at the change: the first frame after it moves by at most one ramp step. */
    TEST_ASSERT_TRUE(fabsf(s_out[0] - before_l) < 0.02f);
    for (uint32_t i = 1; i < BLOCK; ++i) TEST_ASSERT_TRUE(fabsf(s_out[i * 2u] - s_out[(i - 1u) * 2u]) < 0.02f);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.4f, s_out[959 * 2u]);      /* far ear: 2 x 0.5 x 0.4 */
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 1.0f, s_out[959 * 2u + 1u]); /* near ear keeps the gain */
    audio_feed_set_pan(feed, -7.0f);
    audio_feed_set_gain(feed, 100.0f);
    render(960);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 2.0f, s_out[959 * 2u]); /* gain capped at 4 */
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, s_out[959 * 2u + 1u]);
}

void test_a_write_takes_only_what_fits(void) {
    audio_feed_t feed = open_feed(AUDIO_FEED_FRAMES, AUDIO_FEED_FRAMES);
    fill(DC, AUDIO_FEED_FRAMES + 4096);
    TEST_ASSERT_EQUAL_UINT32(AUDIO_FEED_FRAMES, audio_feed_write(feed, s_pcm, AUDIO_FEED_FRAMES + 4096));
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_write(feed, s_pcm, 1));
    TEST_ASSERT_EQUAL_UINT32(AUDIO_FEED_FRAMES, audio_feed_queued(feed));
}

void test_the_pool_is_fixed_and_a_closed_feed_returns(void) {
    audio_feed_t feeds[AUDIO_MAX_FEEDS];
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) feeds[i] = open_feed(480, 960);
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_open(&(audio_feed_config_t){480, 960}).value);
    audio_feed_close(feeds[3]);
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_write(feeds[3], s_pcm, 10));
    audio_feed_t again = open_feed(480, 960);
    TEST_ASSERT_NOT_EQUAL_UINT32(feeds[3].value, again.value);
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_queued(feeds[3]));
}

void test_handles_go_stale_at_shutdown(void) {
    audio_feed_t feed = open_feed(480, 960);
    fill(DC, 480);
    TEST_ASSERT_EQUAL_UINT32(480, audio_feed_write(feed, s_pcm, 480));
    (void)audio_capture_end();
    audio_core_backend_shutdown();
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_write(feed, s_pcm, 480));
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_open(&(audio_feed_config_t){480, 960}).value); /* no device */
    TEST_ASSERT_TRUE(audio_core_backend_init());
    (void)audio_core_backend_user_gesture();
    TEST_ASSERT_TRUE(audio_capture_begin_lockstep());
    audio_feed_t fresh = open_feed(480, 960);
    TEST_ASSERT_NOT_EQUAL_UINT32(feed.value, fresh.value);
    TEST_ASSERT_EQUAL_UINT32(0, audio_feed_write(feed, s_pcm, 480));
    audio_feed_close(feed);
    TEST_ASSERT_EQUAL_UINT32(480, audio_feed_write(fresh, s_pcm, 480));
}

void test_open_write_render_and_close_allocate_nothing(void) {
    const uint64_t before = audio_miniaudio_test_allocation_count();
    fill(DC, 4800);
    for (int round = 0; round < 20; ++round) {
        audio_feed_t feed = open_feed(480, 4800);
        audio_feed_write(feed, s_pcm, 4800);
        audio_feed_set_pan(feed, 0.3f);
        render(2400);
        audio_feed_clear(feed);
        render(BLOCK);
        audio_feed_close(feed);
    }
    TEST_ASSERT_EQUAL_UINT64(before, audio_miniaudio_test_allocation_count());
}

// #region threaded stress
static atomic_bool s_stop;
static atomic_uint s_rendered;
static atomic_bool s_bad;

static void render_until_stopped(void) {
    float block[BLOCK * 2];
    while (!atomic_load(&s_stop)) {
        if (!audio_capture_render(block, BLOCK)) atomic_store(&s_bad, true);
        for (uint32_t i = 0; i < BLOCK * 2u; ++i) {
            if (!(fabsf(block[i]) <= 4.0f * (float)AUDIO_MAX_FEEDS)) atomic_store(&s_bad, true);
        }
        atomic_fetch_add(&s_rendered, 1u);
    }
}

#if defined(_WIN32)
static DWORD WINAPI render_thread(LPVOID unused) {
    (void)unused;
    render_until_stopped();
    return 0;
}
#else
static void *render_thread(void *unused) {
    (void)unused;
    render_until_stopped();
    return NULL;
}
#endif

#if defined(_WIN32)
static HANDLE s_thread;
#else
static pthread_t s_thread;
#endif

static void render_start(void) {
    atomic_store(&s_stop, false);
    atomic_store(&s_rendered, 0u);
    atomic_store(&s_bad, false);
#if defined(_WIN32)
    s_thread = CreateThread(NULL, 0, render_thread, NULL, 0, NULL);
    TEST_ASSERT_NOT_NULL(s_thread);
#else
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_thread, NULL, render_thread, NULL));
#endif
}

static void render_stop(void) {
    atomic_store(&s_stop, true);
#if defined(_WIN32)
    WaitForSingleObject(s_thread, INFINITE);
    CloseHandle(s_thread);
#else
    pthread_join(s_thread, NULL);
#endif
}

void test_writes_clears_and_closes_race_the_audio_thread_safely(void) {
    render_start();
    audio_feed_t feeds[AUDIO_MAX_FEEDS] = {0};
    uint32_t seed = 12345u;
    for (int op = 0; op < 200000 || atomic_load(&s_rendered) < 2000u; ++op) {
        seed = seed * 1664525u + 1013904223u;
        const uint32_t i = (seed >> 8) % AUDIO_MAX_FEEDS;
        switch ((seed >> 20) % 6u) {
        case 0: audio_feed_close(feeds[i]); feeds[i] = audio_feed_open(&(audio_feed_config_t){240 + (seed & 511u), 4800}); break;
        case 1: audio_feed_clear(feeds[i]); break;
        case 2: audio_feed_set_pan(feeds[i], (float)(int)(seed % 200u) / 100.0f - 1.0f); break;
        default: (void)audio_feed_write(feeds[i], s_pcm, 1u + (seed & 1023u)); break;
        }
        (void)audio_feed_queued(feeds[i]);
    }
    render_stop();
    TEST_ASSERT_FALSE(atomic_load(&s_bad));
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) audio_feed_close(feeds[i]);
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) open_feed(480, 960); /* every slot came back */
}

/* A full pool closed and reopened at once (a room left and the next one joined in one frame)
   gets every feed back, even when a close lands while the audio thread reads that feed. */
void test_a_full_pool_reopens_at_once_while_the_audio_thread_reads(void) {
    audio_feed_t feeds[AUDIO_MAX_FEEDS];
    for (uint32_t i = 0; i < AUDIO_MAX_FEEDS; ++i) feeds[i] = open_feed(480, 4800);
    render_start();
    uint32_t refused = 0;
    for (uint32_t round = 0; round < 20000u || atomic_load(&s_rendered) < 1000u; ++round) {
        const uint32_t i = round % AUDIO_MAX_FEEDS;
        (void)audio_feed_write(feeds[i], s_pcm, 480);
        audio_feed_close(feeds[i]);
        feeds[i] = audio_feed_open(&(audio_feed_config_t){480, 4800});
        refused += feeds[i].value == 0u ? 1u : 0u;
    }
    render_stop();
    TEST_ASSERT_EQUAL_UINT32(0, refused);
    TEST_ASSERT_FALSE(atomic_load(&s_bad));
}
// #endregion

int main(void) {
    fill(DC, AUDIO_FEED_FRAMES);
    UNITY_BEGIN();
    RUN_TEST(test_a_feed_starts_at_its_threshold);
    RUN_TEST(test_a_tail_shorter_than_the_start_plays_out_by_the_deadline);
    RUN_TEST(test_a_dry_feed_fades_counts_and_waits_again);
    RUN_TEST(test_a_queue_past_the_cap_skips_to_the_start);
    RUN_TEST(test_a_clear_drops_exactly_what_was_written_before_it);
    RUN_TEST(test_gain_and_pan_ramp_in_the_rendered_channels);
    RUN_TEST(test_a_write_takes_only_what_fits);
    RUN_TEST(test_the_pool_is_fixed_and_a_closed_feed_returns);
    RUN_TEST(test_handles_go_stale_at_shutdown);
    RUN_TEST(test_open_write_render_and_close_allocate_nothing);
    RUN_TEST(test_writes_clears_and_closes_race_the_audio_thread_safely);
    RUN_TEST(test_a_full_pool_reopens_at_once_while_the_audio_thread_reads);
    return UNITY_END();
}
