#ifndef BODY_SYNC_SYNC_WIRE_KEY_H
#define BODY_SYNC_SYNC_WIRE_KEY_H

#include <stdint.h>

/* What body_sync_config_key mixes, open so a test can move each field alone. */
typedef struct sync_key_fields {
    uint32_t state_protocol, record_format, table_version;
    uint32_t tick_hz, authority;
    float bounds_min[3], bounds_max[3];
    float max_speed, max_spin;
} sync_key_fields_t;

uint64_t sync_config_key_of(const sync_key_fields_t *fields);
/* This build's layout versions, every other field zero. */
sync_key_fields_t sync_key_fields_now(void);

#endif
