#include "sync_wire_key.h"

#include <string.h>

#include "features/body_sync/body_sync_table.h"
#include "stub_wire.h"
#include "sync_codec.h"

/* FNV-1a 64, word by word as four little-endian bytes. */
static uint64_t mix(uint64_t hash, uint32_t word) {
    for (int b = 0; b < 4; b++) {
        hash = (hash ^ ((word >> (8 * b)) & 0xFFU)) * 0x100000001B3ULL;
    }
    return hash;
}

/* -0.0 and 0.0 are one limit: their bits would refuse two builds that agree. */
static uint32_t bits_of(float f) {
    f = f == 0.0f ? 0.0f : f;
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

uint64_t sync_config_key_of(const sync_key_fields_t *k) {
    const uint32_t words[] = {k->state_protocol, k->record_format, k->table_version, k->tick_hz, k->authority,
                              bits_of(k->bounds_min[0]), bits_of(k->bounds_min[1]), bits_of(k->bounds_min[2]),
                              bits_of(k->bounds_max[0]), bits_of(k->bounds_max[1]), bits_of(k->bounds_max[2]),
                              bits_of(k->max_speed), bits_of(k->max_spin)};
    uint64_t hash = 0xCBF29CE484222325ULL;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        hash = mix(hash, words[i]);
    }
    return hash;
}

sync_key_fields_t sync_key_fields_now(void) {
    return (sync_key_fields_t){.state_protocol = SYNC_PROTOCOL, .record_format = STUB_RECORD_FORMAT, .table_version = BODY_SYNC_TABLE_VERSION};
}
