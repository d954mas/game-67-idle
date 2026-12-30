#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "features/audio/audio.h"
#include "features/platform_sdk/platform_sdk.h"
#include "features/startup_pack.h"
#include "game_audio.h"
#include "generated/game.h"
#include "generated/music.h"
#include "nt_pack_format.h"
#include "resource/nt_resource.h"

enum { MUSIC_PACK = 7 };

typedef struct play_call_t {
    audio_clip_t clip;
    audio_bus_t bus;
    float gain;
    bool loop;
} play_call_t;

static bool s_backend_available;
static bool s_resource_ready[2];
static unsigned s_audio_init_count;
static unsigned s_audio_shutdown_count;
static unsigned s_clip_load_count[2];
static unsigned s_clip_stream_count;
static nt_pack_state_t s_pack_state;
static unsigned s_open_count;
static unsigned s_retry_count;
static unsigned s_assign_count;
static unsigned s_unload_count;
static audio_clip_state_t s_clip_state[2];
static play_call_t s_play_calls[8];
static unsigned s_play_count;
static audio_voice_t s_stopped_voices[8];
static unsigned s_stop_count;
static float s_master;
static float s_music;
static float s_sfx;
static unsigned s_mix_count;
static bool s_enabled;
static bool s_paused;
static unsigned s_gesture_count;
static platform_sdk_lifecycle_callback_t s_pause_callback;
static platform_sdk_lifecycle_callback_t s_resume_callback;
static void *s_pause_userdata;
static void *s_resume_userdata;
static unsigned s_removed_listener_count;

static bool same_hash(nt_hash64_t lhs, nt_hash64_t rhs) {
    return lhs.value == rhs.value;
}

static unsigned asset_index(nt_hash64_t id) {
    if (same_hash(id, ASSET_BLOB_AUDIO_SFX_UI_CLICK)) return 0;
    if (same_hash(id, ASSET_BLOB_AUDIO_MUSIC_DEMO_JINGLE)) return 1;
    return 2;
}

void setUp(void) {
    s_backend_available = true;
    s_resource_ready[0] = false;
    s_resource_ready[1] = false;
    s_audio_init_count = 0;
    s_audio_shutdown_count = 0;
    s_clip_load_count[0] = 0;
    s_clip_load_count[1] = 0;
    s_clip_stream_count = 0;
    s_pack_state = NT_PACK_STATE_NONE;
    s_open_count = 0;
    s_retry_count = 0;
    s_assign_count = 0;
    s_unload_count = 0;
    s_clip_state[0] = AUDIO_CLIP_STATE_LOADING;
    s_clip_state[1] = AUDIO_CLIP_STATE_LOADING;
    s_play_count = 0;
    s_stop_count = 0;
    s_master = 0.80f;
    s_music = 0.70f;
    s_sfx = 0.60f;
    s_mix_count = 0;
    s_enabled = true;
    s_paused = false;
    s_gesture_count = 0;
    s_pause_callback = NULL;
    s_resume_callback = NULL;
    s_pause_userdata = NULL;
    s_resume_userdata = NULL;
    s_removed_listener_count = 0;
}

void tearDown(void) {
    game_audio_shutdown();
}

nt_resource_t nt_resource_declare(nt_hash64_t resource_id, uint8_t asset_type) {
    const unsigned index = asset_index(resource_id);
    TEST_ASSERT_LESS_THAN_UINT32(2, index);
    TEST_ASSERT_EQUAL_UINT8(NT_ASSET_BLOB, asset_type);
    return (nt_resource_t){index + 1};
}

bool nt_resource_is_ready(nt_resource_t handle) {
    return handle.id >= 1 && handle.id <= 2 && s_resource_ready[handle.id - 1];
}

nt_asset_state_t nt_resource_get_state(nt_resource_t handle) {
    return nt_resource_is_ready(handle) ? NT_ASSET_STATE_READY : NT_ASSET_STATE_NONE;
}

nt_pack_t startup_pack_open_optional(const char *path) {
    TEST_ASSERT_NOT_NULL(strstr(path, "assets/music.ntpack"));
    ++s_open_count;
    s_pack_state = NT_PACK_STATE_LOADING;
    return (nt_pack_t){MUSIC_PACK};
}

void nt_resource_retry(nt_pack_t pack) {
    TEST_ASSERT_EQUAL_UINT32(MUSIC_PACK, pack.id);
    TEST_ASSERT_EQUAL(NT_PACK_STATE_FAILED, s_pack_state);
    ++s_retry_count;
    s_pack_state = NT_PACK_STATE_LOADING;
}

nt_pack_state_t nt_resource_pack_state(nt_pack_t pack) {
    TEST_ASSERT_EQUAL_UINT32(MUSIC_PACK, pack.id);
    return s_pack_state;
}

void nt_resource_assign_all(nt_pack_t pack) {
    TEST_ASSERT_EQUAL_UINT32(MUSIC_PACK, pack.id);
    TEST_ASSERT_EQUAL(NT_PACK_STATE_READY, s_pack_state);
    ++s_assign_count;
    s_resource_ready[1] = true;
}

void nt_resource_close(nt_pack_t pack) {
    TEST_ASSERT_EQUAL_UINT32(MUSIC_PACK, pack.id);
    s_pack_state = NT_PACK_STATE_NONE;
}

void nt_resource_unload(nt_pack_t pack) {
    TEST_ASSERT_EQUAL_UINT32(MUSIC_PACK, pack.id);
    TEST_ASSERT_GREATER_THAN_UINT32(0, s_audio_shutdown_count);
    ++s_unload_count;
}

bool audio_init(void) {
    ++s_audio_init_count;
    return s_backend_available;
}

void audio_shutdown(void) {
    ++s_audio_shutdown_count;
}

void audio_update(void) {}

audio_clip_t audio_clip_load(nt_resource_t blob) {
    TEST_ASSERT_TRUE(nt_resource_is_ready(blob));
    const unsigned index = blob.id - 1;
    ++s_clip_load_count[index];
    return (audio_clip_t){index + 1};
}

audio_clip_t audio_clip_stream(nt_resource_t blob) {
    TEST_ASSERT_TRUE(nt_resource_is_ready(blob));
    TEST_ASSERT_EQUAL_UINT32(2, blob.id);
    ++s_clip_stream_count;
    return (audio_clip_t){2};
}

audio_clip_state_t audio_clip_state(audio_clip_t clip) {
    if (clip.value < 1 || clip.value > 2) return AUDIO_CLIP_STATE_INVALID;
    return s_clip_state[clip.value - 1];
}

void audio_clip_unload(audio_clip_t clip) {
    (void)clip;
}

audio_voice_t audio_play(audio_clip_t clip, audio_bus_t bus, float gain, bool loop) {
    s_play_calls[s_play_count] = (play_call_t){clip, bus, gain, loop};
    ++s_play_count;
    return (audio_voice_t){100 + s_play_count};
}

void audio_voice_stop(audio_voice_t voice) {
    s_stopped_voices[s_stop_count++] = voice;
}

bool audio_voice_is_playing(audio_voice_t voice) {
    (void)voice;
    return false;
}

void audio_set_mix(float master, float music, float sfx) {
    s_master = master;
    s_music = music;
    s_sfx = sfx;
    ++s_mix_count;
}

void audio_set_enabled(bool enabled) {
    s_enabled = enabled;
}

void audio_set_paused(bool paused) {
    s_paused = paused;
}

void audio_on_user_gesture(void) {
    ++s_gesture_count;
}

audio_status_t audio_status(void) {
    return (audio_status_t){
        .available = s_backend_available,
        .unlocked = true,
        .enabled = s_enabled,
        .paused = s_paused,
    };
}

platform_sdk_listener_id_t platform_sdk_on_pause(platform_sdk_lifecycle_callback_t callback, void *userdata) {
    s_pause_callback = callback;
    s_pause_userdata = userdata;
    return 11U;
}

platform_sdk_listener_id_t platform_sdk_on_resume(platform_sdk_lifecycle_callback_t callback, void *userdata) {
    s_resume_callback = callback;
    s_resume_userdata = userdata;
    return 12U;
}

void platform_sdk_remove_listener(platform_sdk_listener_id_t listener_id) {
    TEST_ASSERT_TRUE(listener_id == 11U || listener_id == 12U);
    ++s_removed_listener_count;
}

float settings_master(void) { return s_master; }
float settings_music(void) { return s_music; }
float settings_sfx(void) { return s_sfx; }

static void make_catalog_ready(void) {
    game_audio_on_game_ready();
    game_audio_update();
    s_pack_state = NT_PACK_STATE_READY;
    s_resource_ready[0] = true;
    game_audio_update();
    s_clip_state[0] = AUDIO_CLIP_STATE_READY;
    s_clip_state[1] = AUDIO_CLIP_STATE_READY;
    game_audio_update();
}

void test_music_is_not_opened_during_startup_or_an_input_gesture(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    game_audio_on_user_gesture();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(0, s_open_count);
}

void test_a_loading_pack_is_opened_once_and_taken_once(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    game_audio_on_game_ready();
    game_audio_update();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_open_count);
    TEST_ASSERT_EQUAL_UINT32(0, s_assign_count);
    TEST_ASSERT_EQUAL(GAME_AUDIO_LOAD_LOADING, game_audio_status().music_state);
    s_pack_state = NT_PACK_STATE_READY;
    game_audio_update();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_open_count);
    TEST_ASSERT_EQUAL_UINT32(1, s_assign_count);
}

void test_cues_decode_without_the_music_pack(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    TEST_ASSERT_EQUAL_UINT32(1, s_audio_init_count);
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(0, s_clip_load_count[0]);

    s_resource_ready[0] = true;
    game_audio_update();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_clip_load_count[0]);
    TEST_ASSERT_EQUAL_UINT32(0, s_clip_stream_count);

    game_audio_on_game_ready();
    game_audio_update();
    s_pack_state = NT_PACK_STATE_READY;
    game_audio_update();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_clip_load_count[0]);
    TEST_ASSERT_EQUAL_UINT32(0, s_clip_load_count[1]);
    TEST_ASSERT_EQUAL_UINT32(1, s_clip_stream_count);
}

void test_update_applies_settings_only_when_values_change_and_polls_clip_state(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    s_resource_ready[0] = true;
    game_audio_update();

    TEST_ASSERT_EQUAL_UINT32(1, s_mix_count);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.80f, s_master);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.70f, s_music);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.60f, s_sfx);
    TEST_ASSERT_EQUAL(GAME_AUDIO_LOAD_LOADING, game_audio_status().cue_state);

    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_mix_count);
    s_music = 0.25f;
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(2, s_mix_count);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.25f, s_music);

    s_clip_state[0] = AUDIO_CLIP_STATE_READY;
    game_audio_update();
    TEST_ASSERT_EQUAL(GAME_AUDIO_LOAD_READY, game_audio_status().cue_state);
}

void test_play_cue_uses_the_catalog_sfx_bus_and_gain(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    make_catalog_ready();

    TEST_ASSERT_TRUE(game_audio_play_cue(GAME_AUDIO_CUE_UI_CLICK));
    TEST_ASSERT_EQUAL_UINT32(1, s_play_count);
    TEST_ASSERT_EQUAL(AUDIO_BUS_SFX, s_play_calls[0].bus);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.80f, s_play_calls[0].gain);
    TEST_ASSERT_FALSE(s_play_calls[0].loop);
    TEST_ASSERT_FALSE(game_audio_play_cue(GAME_AUDIO_CUE_COUNT));
    TEST_ASSERT_EQUAL_UINT32(1, s_play_count);
}

void test_music_play_replaces_the_previous_voice_and_stop_is_idempotent(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    make_catalog_ready();

    TEST_ASSERT_TRUE(game_audio_play_music(GAME_MUSIC_TRACK_DEMO_JINGLE, true));
    TEST_ASSERT_EQUAL(AUDIO_BUS_MUSIC, s_play_calls[0].bus);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 1.0f, s_play_calls[0].gain);
    TEST_ASSERT_TRUE(s_play_calls[0].loop);
    TEST_ASSERT_EQUAL_UINT32(0, s_stop_count);

    TEST_ASSERT_TRUE(game_audio_play_music(GAME_MUSIC_TRACK_DEMO_JINGLE, false));
    TEST_ASSERT_FALSE(s_play_calls[1].loop);
    TEST_ASSERT_EQUAL_UINT32(1, s_stop_count);
    TEST_ASSERT_EQUAL_UINT32(101, s_stopped_voices[0].value);

    game_audio_stop_music();
    game_audio_stop_music();
    TEST_ASSERT_EQUAL_UINT32(2, s_stop_count);
    TEST_ASSERT_EQUAL_UINT32(102, s_stopped_voices[1].value);
}

void test_controls_are_forwarded_and_unavailable_backend_is_reported(void) {
    s_backend_available = false;
    TEST_ASSERT_FALSE(game_audio_init());
    game_audio_on_game_ready();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(0, s_open_count);
    TEST_ASSERT_TRUE(game_audio_status().initialized);
    TEST_ASSERT_FALSE(game_audio_status().available);
    TEST_ASSERT_FALSE(game_audio_play_cue(GAME_AUDIO_CUE_UI_CLICK));
    TEST_ASSERT_FALSE(game_audio_play_music(GAME_MUSIC_TRACK_DEMO_JINGLE, true));
    TEST_ASSERT_EQUAL_UINT32(0, s_play_count);

    game_audio_set_enabled(false);
    game_audio_set_paused(true);
    game_audio_on_user_gesture();
    TEST_ASSERT_FALSE(s_enabled);
    TEST_ASSERT_TRUE(s_paused);
    TEST_ASSERT_EQUAL_UINT32(1, s_gesture_count);
    TEST_ASSERT_FALSE(game_audio_status().enabled);
    TEST_ASSERT_TRUE(game_audio_status().paused);
}

void test_muted_music_waits_after_game_ready_and_pending_load_is_unloaded_after_audio_shutdown(void) {
    s_music = 0.0f;
    TEST_ASSERT_TRUE(game_audio_init());
    game_audio_on_game_ready();
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(0, s_open_count);
    s_music = 0.7f;
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_open_count);
    TEST_ASSERT_EQUAL(GAME_AUDIO_LOAD_LOADING, game_audio_status().music_state);
    game_audio_shutdown();
    TEST_ASSERT_EQUAL_UINT32(1, s_audio_shutdown_count);
    TEST_ASSERT_EQUAL_UINT32(1, s_unload_count);
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_open_count);
}

void test_music_failure_preserves_cues_and_retries_only_after_mute_unmute(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    game_audio_on_game_ready();
    s_resource_ready[0] = true;
    s_clip_state[0] = AUDIO_CLIP_STATE_READY;
    game_audio_update();
    s_pack_state = NT_PACK_STATE_FAILED;
    game_audio_update();
    TEST_ASSERT_EQUAL(GAME_AUDIO_LOAD_FAILED, game_audio_status().music_state);
    TEST_ASSERT_TRUE(game_audio_play_cue(GAME_AUDIO_CUE_UI_CLICK));
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(0, s_retry_count);
    s_music = 0.0f;
    game_audio_update();
    s_music = 0.7f;
    game_audio_update();
    TEST_ASSERT_EQUAL_UINT32(1, s_retry_count);
    TEST_ASSERT_EQUAL_UINT32(1, s_open_count);
    s_pack_state = NT_PACK_STATE_READY;
    s_clip_state[1] = AUDIO_CLIP_STATE_READY;
    game_audio_update();
    TEST_ASSERT_EQUAL(GAME_AUDIO_LOAD_READY, game_audio_status().music_state);
    TEST_ASSERT_TRUE(game_audio_play_music(GAME_MUSIC_TRACK_DEMO_JINGLE, true));
}

static bool pack_has_blob(const char *path, nt_hash64_t id) {
    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    NtPackHeader header;
    TEST_ASSERT_EQUAL_UINT32(1, fread(&header, sizeof header, 1, file));
    TEST_ASSERT_EQUAL_UINT32(NT_PACK_MAGIC, header.magic);
    TEST_ASSERT_EQUAL_UINT16(NT_PACK_VERSION, header.version);
    bool found = false;
    for (uint16_t i = 0; i < header.asset_count; ++i) {
        NtAssetEntry entry;
        TEST_ASSERT_EQUAL_UINT32(1, fread(&entry, sizeof entry, 1, file));
        if (entry.resource_id == id.value && entry.asset_type == NT_ASSET_BLOB) found = true;
    }
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
    return found;
}

void test_music_and_cues_ship_in_separate_packs(void) {
    TEST_ASSERT_TRUE(pack_has_blob(GAME_AUDIO_CORE_PACK_PATH, ASSET_BLOB_AUDIO_SFX_UI_CLICK));
    TEST_ASSERT_FALSE(pack_has_blob(GAME_AUDIO_CORE_PACK_PATH, ASSET_BLOB_AUDIO_MUSIC_DEMO_JINGLE));
    TEST_ASSERT_TRUE(pack_has_blob(GAME_AUDIO_MUSIC_PACK_PATH, ASSET_BLOB_AUDIO_MUSIC_DEMO_JINGLE));
    TEST_ASSERT_FALSE(pack_has_blob(GAME_AUDIO_MUSIC_PACK_PATH, ASSET_BLOB_AUDIO_SFX_UI_CLICK));
}

void test_platform_pause_and_resume_are_bound_and_removed_with_the_catalog(void) {
    TEST_ASSERT_TRUE(game_audio_init());
    TEST_ASSERT_NOT_NULL(s_pause_callback);
    TEST_ASSERT_NOT_NULL(s_resume_callback);

    s_pause_callback(s_pause_userdata);
    TEST_ASSERT_TRUE(s_paused);
    s_resume_callback(s_resume_userdata);
    TEST_ASSERT_FALSE(s_paused);

    game_audio_shutdown();
    TEST_ASSERT_EQUAL_UINT32(2, s_removed_listener_count);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_music_is_not_opened_during_startup_or_an_input_gesture);
    RUN_TEST(test_a_loading_pack_is_opened_once_and_taken_once);
    RUN_TEST(test_cues_decode_without_the_music_pack);
    RUN_TEST(test_update_applies_settings_only_when_values_change_and_polls_clip_state);
    RUN_TEST(test_play_cue_uses_the_catalog_sfx_bus_and_gain);
    RUN_TEST(test_music_play_replaces_the_previous_voice_and_stop_is_idempotent);
    RUN_TEST(test_controls_are_forwarded_and_unavailable_backend_is_reported);
    RUN_TEST(test_platform_pause_and_resume_are_bound_and_removed_with_the_catalog);
    RUN_TEST(test_muted_music_waits_after_game_ready_and_pending_load_is_unloaded_after_audio_shutdown);
    RUN_TEST(test_music_failure_preserves_cues_and_retries_only_after_mute_unmute);
    RUN_TEST(test_music_and_cues_ship_in_separate_packs);
    return UNITY_END();
}
