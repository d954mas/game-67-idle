#ifndef FEATURES_STARTUP_PACK_H
#define FEATURES_STARTUP_PACK_H

#include "resource/nt_resource.h"

/* On success the caller owns the mount until nt_resource_unmount. */
bool startup_pack_open(nt_hash32_t id, int16_t priority, const char *path);
void startup_pack_after_present(void);

#endif
