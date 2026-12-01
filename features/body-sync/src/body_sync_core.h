#ifndef BODY_SYNC_CORE_H
#define BODY_SYNC_CORE_H

/* What both implementations share with code built on either: their authority, read only. */

#include "features/body_sync/body_sync.h"
#include "sync_authority.h"

const sync_authority_t *body_sync_core_authority(const body_sync_t *sync);

#endif
