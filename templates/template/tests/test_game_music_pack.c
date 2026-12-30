#include "unity.h"
#include "features/startup_pack.h"
#include "game_asset_paths.h"
#include "game_music_pack.h"
#include <stdio.h>
#include <string.h>

static unsigned s_opens, s_retries, s_assigns, s_closes;
static nt_pack_state_t s_state;

void setUp(void) {
    s_opens = s_retries = s_assigns = s_closes = 0U;
    s_state = NT_PACK_STATE_NONE;
    game_music_pack_init();
}

void tearDown(void) {}

bool game_asset_paths_resolve(const char *relative, char *out, size_t cap) {
    return snprintf(out, cap, "%s", relative) > 0;
}

nt_pack_t startup_pack_open_optional(const char *path) {
    TEST_ASSERT_EQUAL_STRING("assets/music.ntpack", path);
    ++s_opens;
    s_state = NT_PACK_STATE_LOADING;
    return (nt_pack_t){1U};
}

nt_pack_state_t nt_resource_pack_state(nt_pack_t pack) { (void)pack; return s_state; }

void nt_resource_retry(nt_pack_t pack) {
    (void)pack;
    TEST_ASSERT_EQUAL_INT(NT_PACK_STATE_FAILED, s_state);
    ++s_retries;
    s_state = NT_PACK_STATE_LOADING;
}

void nt_resource_assign_all(nt_pack_t pack) {
    (void)pack;
    TEST_ASSERT_EQUAL_INT(NT_PACK_STATE_READY, s_state);
    ++s_assigns;
}

void nt_resource_close(nt_pack_t pack) {
    (void)pack;
    ++s_closes;
    s_state = NT_PACK_STATE_NONE;
}

static void test_music_waits_for_a_presented_frame_and_wanted_mix(void) {
    game_music_pack_update(true);
    TEST_ASSERT_EQUAL_UINT(0, s_opens);
    game_music_pack_after_present();
    game_music_pack_update(false);
    TEST_ASSERT_EQUAL_UINT(0, s_opens);
    game_music_pack_update(true);
    game_music_pack_update(true);
    TEST_ASSERT_EQUAL_UINT(1, s_opens);
}

static void test_a_ready_pack_is_taken_once(void) {
    game_music_pack_after_present();
    game_music_pack_update(true);
    s_state = NT_PACK_STATE_READY;
    for (unsigned i = 0; i < 20; ++i) { game_music_pack_update(true); }
    TEST_ASSERT_EQUAL_UINT(1, s_opens);
    TEST_ASSERT_EQUAL_UINT(1, s_assigns);
    TEST_ASSERT_EQUAL_UINT(1, s_closes);
}

static void test_terminal_failure_retries_only_when_requested_again(void) {
    game_music_pack_after_present();
    game_music_pack_update(true);
    s_state = NT_PACK_STATE_FAILED;
    for (unsigned i = 0; i < 20; ++i) { game_music_pack_update(true); }
    TEST_ASSERT_EQUAL_UINT(0, s_retries);
    game_music_pack_update(false);
    game_music_pack_update(true);
    TEST_ASSERT_EQUAL_UINT(1, s_opens);
    TEST_ASSERT_EQUAL_UINT(1, s_retries);
}

static void test_failure_while_muted_recovers_on_the_first_unmute(void) {
    game_music_pack_after_present();
    game_music_pack_update(true);
    game_music_pack_update(false);
    s_state = NT_PACK_STATE_FAILED;
    game_music_pack_update(true);
    TEST_ASSERT_EQUAL_UINT(1, s_retries);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_music_waits_for_a_presented_frame_and_wanted_mix);
    RUN_TEST(test_a_ready_pack_is_taken_once);
    RUN_TEST(test_terminal_failure_retries_only_when_requested_again);
    RUN_TEST(test_failure_while_muted_recovers_on_the_first_unmute);
    return UNITY_END();
}
