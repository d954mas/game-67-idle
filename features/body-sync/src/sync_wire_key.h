#ifndef BODY_SYNC_SYNC_WIRE_KEY_H
#define BODY_SYNC_SYNC_WIRE_KEY_H

#include <stdint.h>

/* body_sync_wire_key's mix of the four layout versions, open so a test can move each alone. */
uint64_t sync_wire_key_of(uint32_t state_protocol, uint32_t stub_version, uint32_t record_format, uint32_t table_version);

#endif
