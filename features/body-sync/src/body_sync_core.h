#ifndef BODY_SYNC_CORE_H
#define BODY_SYNC_CORE_H

/* The seam's authority and playback, read only, for code built on it. */

#include "features/body_sync/body_sync.h"
#include "sync_authority.h"
#include "sync_playback.h"

const sync_authority_t *body_sync_core_authority(const body_sync_t *sync);
const sync_playback_t *body_sync_core_playback(const body_sync_t *sync);
const body_sync_config_t *body_sync_core_config(const body_sync_t *sync);
/* Whether body_sync_bind takes `bind` under `id` but for a slot already bound: the INVALID
   conditions alone, so a caller can test every body before it changes any. */
bool body_sync_core_bindable(const body_sync_t *sync, body_sync_id_t id, const body_sync_bind_t *bind);

#endif
