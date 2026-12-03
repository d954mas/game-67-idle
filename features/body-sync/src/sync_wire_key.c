#include "sync_wire_key.h"

#include "features/body_sync/body_sync_table.h"
#include "features/body_sync/body_sync_types.h"
#include "stub_wire.h"
#include "sync_codec.h"

/* FNV-1a 64 over the four versions, each as four little-endian bytes. */
uint64_t sync_wire_key_of(uint32_t state_protocol, uint32_t stub_version, uint32_t record_format, uint32_t table_version) {
    const uint32_t parts[4] = {state_protocol, stub_version, record_format, table_version};
    uint64_t hash = 0xCBF29CE484222325ULL;
    for (int i = 0; i < 4; i++) {
        for (int b = 0; b < 4; b++) {
            hash = (hash ^ ((parts[i] >> (8 * b)) & 0xFFU)) * 0x100000001B3ULL;
        }
    }
    return hash;
}

uint64_t body_sync_wire_key(void) { return sync_wire_key_of(SYNC_PROTOCOL, STUB_WIRE_VERSION, STUB_RECORD_FORMAT, BODY_SYNC_TABLE_VERSION); }
