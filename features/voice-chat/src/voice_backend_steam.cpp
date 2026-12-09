#include "features/voice_chat/voice_backend_steam.h"

#include "features/steam_platform/steam_platform.h"

#include <steam/isteamfriends.h>
#include <steam/isteamuser.h>

#include <stdlib.h>

#include <chrono>

namespace {

/* A packet bigger than the session's buffer is read into this and dropped; one bigger still
   means Steam has piled up more than a stall's worth, and a restart empties it. */
constexpr uint32 kOversizeDrain = 8192;
constexpr uint32 kDecodeRate = 48000; /* the mixer's rate: no resampling after Steam */
/* Steam cannot list devices, so a missing microphone is tried again by recording once more. */
constexpr std::chrono::seconds kNoMicRetry{2};

using clock_type = std::chrono::steady_clock;

struct steam_backend {
    voice_backend_t base; /* first: the seam hands out this pointer */
    bool recording;
    bool tail; /* stopped; GetVoice still answers until NotRecording */
    voice_backend_status_t status;
    clock_type::time_point no_mic_retry_at;
    uint8 drain[kOversizeDrain];
};

bool s_live;

/* Every call checks: a game that stops Steam before closing voice must not crash on the way out. */
bool live() { return steam_platform_ready() && SteamUser() != nullptr && SteamFriends() != nullptr; }

void note(steam_backend *b, EVoiceResult result) {
    if (result == k_EVoiceResultRestricted) b->status = VOICE_BACKEND_RESTRICTED;
    if (result == k_EVoiceResultNotInitialized && b->status == VOICE_BACKEND_READY) {
        b->status = VOICE_BACKEND_NO_MIC;
        b->no_mic_retry_at = clock_type::now() + kNoMicRetry;
    }
}

void steam_record(voice_backend_t *backend, bool on) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    if (on == b->recording || !live()) return;
    b->recording = on;
    b->tail = !on;
    if (on) {
        SteamUser()->StartVoiceRecording();
    } else {
        SteamUser()->StopVoiceRecording(); /* GetVoice answers the tail until NotRecording */
    }
}

uint32_t steam_capture(voice_backend_t *backend, uint8_t *out, uint32_t capacity) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    if (!live()) {
        b->tail = false;
        return 0;
    }
    uint32 available = 0;
    EVoiceResult result = SteamUser()->GetAvailableVoice(&available);
    note(b, result);
    if (result == k_EVoiceResultNotRecording || result == k_EVoiceResultRestricted || result == k_EVoiceResultNotInitialized) b->tail = false;
    if (result != k_EVoiceResultOK || available == 0) return 0;
    uint32 written = 0;
    result = SteamUser()->GetVoice(true, out, capacity, &written);
    note(b, result);
    if (result == k_EVoiceResultOK) return written;
    if (result != k_EVoiceResultBufferTooSmall) return 0;
    result = SteamUser()->GetVoice(true, b->drain, kOversizeDrain, &written);
    if (result == k_EVoiceResultBufferTooSmall && b->recording) {
        SteamUser()->StopVoiceRecording();
        SteamUser()->StartVoiceRecording();
    }
    return 0;
}

uint32_t steam_decode(voice_backend_t *backend, const uint8_t *data, uint32_t size, int16_t *pcm, uint32_t capacity_frames) {
    (void)backend;
    if (!live()) return 0;
    uint32 written = 0;
    const EVoiceResult result = SteamUser()->DecompressVoice(data, size, pcm, capacity_frames * 2u, &written, kDecodeRate);
    return result == k_EVoiceResultOK ? written / 2u : 0u;
}

voice_backend_status_t steam_status(voice_backend_t *backend) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    if (b->status == VOICE_BACKEND_NO_MIC && clock_type::now() >= b->no_mic_retry_at) b->status = VOICE_BACKEND_READY;
    return b->status;
}

bool steam_blocked(voice_backend_t *backend, uint64_t identity) {
    (void)backend;
    if (!live()) return false;
    const EFriendRelationship relation = SteamFriends()->GetFriendRelationship(CSteamID(static_cast<uint64>(identity)));
    return relation == k_EFriendRelationshipIgnored || relation == k_EFriendRelationshipIgnoredFriend;
}

void steam_transmitting(voice_backend_t *backend, bool on) {
    (void)backend;
    if (!live()) return;
    SteamFriends()->SetInGameVoiceSpeaking(SteamUser()->GetSteamID(), on);
}

void steam_destroy(voice_backend_t *backend) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    if (b->recording && live()) SteamUser()->StopVoiceRecording();
    s_live = false;
    free(b);
}

bool steam_tail_pending(voice_backend_t *backend) { return reinterpret_cast<steam_backend *>(backend)->tail; }

const voice_backend_ops_t kSteamOps = {steam_record, steam_capture, steam_decode, steam_status, steam_blocked, steam_transmitting, steam_destroy, steam_tail_pending};

} // namespace

extern "C" voice_backend_t *voice_backend_steam_open(void) {
    if (s_live || !live()) return nullptr;
    steam_backend *b = static_cast<steam_backend *>(calloc(1, sizeof(steam_backend)));
    if (b == nullptr) return nullptr;
    b->base.ops = &kSteamOps;
    b->base.codec = VOICE_CODEC_STEAM;
    b->status = VOICE_BACKEND_READY;
    s_live = true;
    return &b->base;
}
