#ifndef FEATURES_VOICE_CHAT_VOICE_BACKEND_STEAM_H
#define FEATURES_VOICE_CHAT_VOICE_BACKEND_STEAM_H

#include "features/voice_chat/voice_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Steam Voice (ISteamUser): Steam records, encodes and decodes at 48 kHz; game thread only.
   Recording is process-global, so one instance lives at a time: a mic test inside a room reuses
   the room's session. NULL without the SDK, before steam_platform_ready(), or while another
   instance lives. Destroy with ops->destroy. Blocked is the friend relationship Ignored or
   IgnoredFriend; the transmitting hint is SetInGameVoiceSpeaking. */
voice_backend_t *voice_backend_steam_open(void);

#ifdef __cplusplus
}
#endif

#endif
