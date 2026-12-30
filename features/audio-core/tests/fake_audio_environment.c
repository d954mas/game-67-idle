#include "fake_audio_environment.h"

#include "blob/nt_blob.h"
#include "nt_pack_format.h"
#include "resource/nt_resource.h"

#include <string.h>

#define FAKE_LIMIT 128u
#define FAKE_BYTES 4u

typedef struct fake_resource_t {
    uint32_t name;
    uint32_t size;
    bool ready;
    bool used;
    uint8_t bytes[FAKE_BYTES];
} fake_resource_t;

typedef struct fake_decode_t {
    uint32_t state;
    bool used;
    uint8_t copied[FAKE_BYTES];
} fake_decode_t;

typedef struct fake_voice_t {
    float gain;
    float pitch;
    bool used;
    bool active;
} fake_voice_t;

static const uint8_t k_original[FAKE_BYTES] = {0x52, 0x49, 0x46, 0x46};
static fake_resource_t s_resources[FAKE_LIMIT];
static fake_decode_t s_decodes[FAKE_LIMIT];
static fake_voice_t s_voices[FAKE_LIMIT];
static uint32_t s_decode_begins;
static uint32_t s_stream_opens;
static uint32_t s_clip_destroys;
static uint32_t s_voice_stops;
static uint32_t s_mix_applies;
static uint32_t s_gain_sets;
static uint32_t s_gestures;
static uint32_t s_shutdowns;
static uint32_t s_plays;
static float s_master;
static float s_music;
static float s_sfx;
static bool s_enabled;
static bool s_paused;
static bool s_available;
static bool s_backend_unlocked;
static bool s_gesture_result;
static bool s_gesture_unlocks_immediately;

void fake_audio_reset(void) {
    memset(s_resources, 0, sizeof(s_resources));
    memset(s_decodes, 0, sizeof(s_decodes));
    memset(s_voices, 0, sizeof(s_voices));
    s_decode_begins = 0;
    s_stream_opens = 0;
    s_clip_destroys = 0;
    s_voice_stops = 0;
    s_mix_applies = 0;
    s_gain_sets = 0;
    s_gestures = 0;
    s_shutdowns = 0;
    s_plays = 0;
    s_master = 1.0f;
    s_music = 1.0f;
    s_sfx = 1.0f;
    s_enabled = true;
    s_paused = false;
    s_available = true;
    s_backend_unlocked = false;
    s_gesture_result = true;
    s_gesture_unlocks_immediately = true;
}

static void add_resource(uint32_t name, bool ready, uint32_t size) {
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (!s_resources[i].used) {
            s_resources[i].used = true;
            s_resources[i].name = name;
            s_resources[i].ready = ready;
            s_resources[i].size = size;
            memcpy(s_resources[i].bytes, k_original, FAKE_BYTES);
            return;
        }
    }
}

static fake_resource_t *find_resource(uint32_t name) {
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (s_resources[i].used && s_resources[i].name == name) return &s_resources[i];
    }
    return NULL;
}

void fake_audio_add_ready_blob(uint32_t name) { add_resource(name, true, FAKE_BYTES); }
void fake_audio_add_not_ready_blob(uint32_t name) { add_resource(name, false, 0); }
void fake_audio_add_empty_blob(uint32_t name) { add_resource(name, true, 0); }

void fake_audio_mutate_and_evict_source(uint32_t name) {
    fake_resource_t *resource = find_resource(name);
    if (resource == NULL) return;
    memset(resource->bytes, 0xEE, sizeof(resource->bytes));
    resource->used = false;
}

bool fake_audio_pending_decode_owns_original_bytes(void) {
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (s_decodes[i].used && s_decodes[i].state == 0) {
            return memcmp(s_decodes[i].copied, k_original, FAKE_BYTES) == 0;
        }
    }
    return false;
}

void fake_audio_complete_next_decode(bool success) {
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (s_decodes[i].used && s_decodes[i].state == 0) {
            s_decodes[i].state = success ? 1u : 2u;
            return;
        }
    }
}

void fake_audio_finish_oldest_voice(void) {
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (s_voices[i].used && s_voices[i].active) {
            s_voices[i].active = false;
            return;
        }
    }
}

void fake_audio_set_backend_available(bool available) { s_available = available; }
void fake_audio_set_backend_unlocked(bool unlocked) { s_backend_unlocked = unlocked; }
void fake_audio_set_gesture_result(bool result) { s_gesture_result = result; }
void fake_audio_set_gesture_unlocks_immediately(bool unlocks) { s_gesture_unlocks_immediately = unlocks; }
uint32_t fake_audio_backend_decode_begin_count(void) { return s_decode_begins; }
uint32_t fake_audio_backend_stream_open_count(void) { return s_stream_opens; }
uint32_t fake_audio_backend_clip_destroy_count(void) { return s_clip_destroys; }
uint32_t fake_audio_backend_voice_stop_count(void) { return s_voice_stops; }
uint32_t fake_audio_backend_mix_apply_count(void) { return s_mix_applies; }
uint32_t fake_audio_backend_gain_set_count(void) { return s_gain_sets; }
uint32_t fake_audio_backend_gesture_count(void) { return s_gestures; }
uint32_t fake_audio_backend_shutdown_count(void) { return s_shutdowns; }
uint32_t fake_audio_backend_play_count(void) { return s_plays; }
float fake_audio_backend_master(void) { return s_master; }
float fake_audio_backend_music(void) { return s_music; }
float fake_audio_backend_sfx(void) { return s_sfx; }
bool fake_audio_backend_enabled(void) { return s_enabled; }
bool fake_audio_backend_paused(void) { return s_paused; }

bool nt_resource_is_ready(nt_resource_t handle) {
    const fake_resource_t *resource = find_resource(handle.id);
    return resource != NULL && resource->ready;
}
uint8_t nt_resource_get_asset_type(nt_resource_t handle) { return handle.id != 0 ? NT_ASSET_BLOB : 0; }
uint32_t nt_resource_get(nt_resource_t handle) { return handle.id; }

nt_blob_view_t nt_blob_read(nt_blob_t blob) {
    const fake_resource_t *resource = find_resource(blob.id);
    return resource == NULL ? (nt_blob_view_t){0} : (nt_blob_view_t){resource->bytes, resource->size};
}

bool audio_core_backend_init(void) { return s_available; }
void audio_core_backend_shutdown(void) { ++s_shutdowns; }
void audio_core_backend_update(void) {}

uint32_t audio_core_backend_decode_begin(const void *bytes, uint32_t size) {
    if (bytes == NULL || size != FAKE_BYTES) return 0;
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (!s_decodes[i].used) {
            s_decodes[i].used = true;
            s_decodes[i].state = 0;
            memcpy(s_decodes[i].copied, bytes, FAKE_BYTES);
            ++s_decode_begins;
            return i + 1;
        }
    }
    return 0;
}

uint32_t audio_core_backend_stream_open(const void *bytes, uint32_t size) {
    if (bytes == NULL || size != FAKE_BYTES) return 0;
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (!s_decodes[i].used) {
            s_decodes[i].used = true;
            s_decodes[i].state = 1;
            memcpy(s_decodes[i].copied, bytes, FAKE_BYTES);
            ++s_stream_opens;
            return i + 1;
        }
    }
    return 0;
}

uint32_t audio_core_backend_decode_state(uint32_t clip) {
    if (clip == 0 || clip > FAKE_LIMIT || !s_decodes[clip - 1].used) return 2;
    return s_decodes[clip - 1].state;
}

void audio_core_backend_clip_destroy(uint32_t clip) {
    if (clip > 0 && clip <= FAKE_LIMIT && s_decodes[clip - 1].used) {
        s_decodes[clip - 1].used = false;
        ++s_clip_destroys;
    }
}

uint32_t audio_core_backend_voice_play(uint32_t clip, uint32_t bus, float gain, bool loop) {
    (void)bus;
    (void)loop;
    if (audio_core_backend_decode_state(clip) != 1) return 0;
    for (uint32_t i = 0; i < FAKE_LIMIT; ++i) {
        if (!s_voices[i].used) {
            s_voices[i].used = true;
            s_voices[i].active = true;
            s_voices[i].gain = gain;
            s_voices[i].pitch = 1.0f;
            ++s_plays;
            return i + 1;
        }
    }
    return 0;
}

bool audio_core_backend_voice_active(uint32_t voice) {
    return voice > 0 && voice <= FAKE_LIMIT && s_voices[voice - 1].used && s_voices[voice - 1].active;
}

void audio_core_backend_voice_set_gain(uint32_t voice, float gain) {
    ++s_gain_sets;
    if (voice > 0 && voice <= FAKE_LIMIT && s_voices[voice - 1].used) s_voices[voice - 1].gain = gain;
}

void audio_core_backend_voice_set_pitch(uint32_t voice, float pitch) {
    if (voice > 0 && voice <= FAKE_LIMIT && s_voices[voice - 1].used) s_voices[voice - 1].pitch = pitch;
}

float fake_audio_backend_voice_gain(uint32_t voice) {
    return voice > 0 && voice <= FAKE_LIMIT ? s_voices[voice - 1].gain : 0.0f;
}

float fake_audio_backend_voice_pitch(uint32_t voice) {
    return voice > 0 && voice <= FAKE_LIMIT ? s_voices[voice - 1].pitch : 0.0f;
}

void audio_core_backend_voice_stop(uint32_t voice) {
    if (voice > 0 && voice <= FAKE_LIMIT && s_voices[voice - 1].used) {
        s_voices[voice - 1].used = false;
        s_voices[voice - 1].active = false;
        ++s_voice_stops;
    }
}

void audio_core_backend_set_mix(float master, float music, float sfx) {
    s_master = master;
    s_music = music;
    s_sfx = sfx;
    ++s_mix_applies;
}
void audio_core_backend_set_enabled(bool enabled) { s_enabled = enabled; }
void audio_core_backend_set_paused(bool paused) { s_paused = paused; }
bool audio_core_backend_user_gesture(void) {
    ++s_gestures;
    if (s_gesture_result && s_gesture_unlocks_immediately) s_backend_unlocked = true;
    return s_gesture_result;
}
bool audio_core_backend_is_unlocked(void) { return s_backend_unlocked; }
