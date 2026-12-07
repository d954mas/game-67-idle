#include "features/voice_chat/voice_backend_steam.h"

#include "features/steam_platform/steam_platform.h"

#include <steam/isteamfriends.h>
#include <steam/isteamuser.h>

#include <stdlib.h>

namespace {

/* A packet bigger than the session's buffer is read into this and dropped; one bigger still
   means Steam has piled up more than a stall's worth, and a restart empties it. */
constexpr uint32 kOversizeDrain = 8192;
constexpr uint32 kDecodeRate = 48000; /* the mixer's rate: no resampling after Steam */

struct steam_backend {
    voice_backend_t base; /* first: the seam hands out this pointer */
    bool recording;
    voice_backend_status_t status;
    uint8 drain[kOversizeDrain];
};

bool s_live;

void note(steam_backend *b, EVoiceResult result) {
    if (result == k_EVoiceResultRestricted) b->status = VOICE_BACKEND_RESTRICTED;
    if (result == k_EVoiceResultNotInitialized) b->status = VOICE_BACKEND_NO_MIC;
}

void steam_record(voice_backend_t *backend, bool on) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    if (on == b->recording) return;
    b->recording = on;
    if (on) {
        SteamUser()->StartVoiceRecording();
    } else {
        SteamUser()->StopVoiceRecording(); /* GetVoice answers the tail until NotRecording */
    }
}

uint32_t steam_capture(voice_backend_t *backend, uint8_t *out, uint32_t capacity) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    uint32 available = 0;
    EVoiceResult result = SteamUser()->GetAvailableVoice(&available);
    note(b, result);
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
    uint32 written = 0;
    const EVoiceResult result = SteamUser()->DecompressVoice(data, size, pcm, capacity_frames * 2u, &written, kDecodeRate);
    return result == k_EVoiceResultOK ? written / 2u : 0u;
}

voice_backend_status_t steam_status(voice_backend_t *backend) { return reinterpret_cast<steam_backend *>(backend)->status; }

bool steam_blocked(voice_backend_t *backend, uint64_t identity) {
    (void)backend;
    const EFriendRelationship relation = SteamFriends()->GetFriendRelationship(CSteamID(static_cast<uint64>(identity)));
    return relation == k_EFriendRelationshipIgnored || relation == k_EFriendRelationshipIgnoredFriend;
}

void steam_transmitting(voice_backend_t *backend, bool on) {
    (void)backend;
    SteamFriends()->SetInGameVoiceSpeaking(SteamUser()->GetSteamID(), on);
}

void steam_destroy(voice_backend_t *backend) {
    steam_backend *b = reinterpret_cast<steam_backend *>(backend);
    if (b->recording) SteamUser()->StopVoiceRecording();
    s_live = false;
    free(b);
}

const voice_backend_ops_t kSteamOps = {steam_record, steam_capture, steam_decode, steam_status, steam_blocked, steam_transmitting, steam_destroy};

} // namespace

extern "C" voice_backend_t *voice_backend_steam_open(void) {
    if (s_live || !steam_platform_ready() || SteamUser() == nullptr || SteamFriends() == nullptr) return nullptr;
    steam_backend *b = static_cast<steam_backend *>(calloc(1, sizeof(steam_backend)));
    if (b == nullptr) return nullptr;
    b->base.ops = &kSteamOps;
    b->base.codec = VOICE_CODEC_STEAM;
    b->status = VOICE_BACKEND_READY;
    s_live = true;
    return &b->base;
}
