#ifndef FEATURES_STARTUP_PACK_H
#define FEATURES_STARTUP_PACK_H

#include "resource/nt_resource.h"

/* Where the packs of a game come from: a file natively, a URL on the web, where the game calls nt_http_update each frame.
 * Then it follows the engine's pattern: assign_all and close once READY. */

/* The game cannot start without it: a player waits, so the attempts end and the pack is FAILED. */
nt_pack_t startup_pack_open(const char *path);
/* Comes while the game is played: a broken connection is tried again without end, a 4xx answer or a broken file still
 * ends in FAILED. */
nt_pack_t startup_pack_open_optional(const char *path);

#endif
