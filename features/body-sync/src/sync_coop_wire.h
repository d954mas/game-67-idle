#ifndef BODY_SYNC_SYNC_COOP_WIRE_H
#define BODY_SYNC_SYNC_COOP_WIRE_H

/* The adapter's envelope on coop's records lane: a family byte, then the seam's own record or the
   game's bytes. Pure C, no Box3D, so its parser is tested and fuzzed alone.

   SEAM records, host to guest only (bytes little-endian):
   - SPAWN: kind 1, then a body_sync_table of one entry: a body the host spawned, with no holder;
   - UNBIND: kind 2, id 4;
   - CHARACTER: kind 3, seat 1, id 4 (BODY_SYNC_ID_NONE: the seat has none). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "features/body_sync/body_sync_table.h"

enum {
    /* The layout's version: body_sync_coop_config_key folds it in. */
    SYNC_COOP_WIRE_VERSION = 1,
    SYNC_COOP_FAMILY_SEAM = 1,
    SYNC_COOP_FAMILY_GAME = 2,
    SYNC_COOP_SPAWN = 1,
    SYNC_COOP_UNBIND = 2,
    SYNC_COOP_CHARACTER = 3,
    SYNC_COOP_SEAM_MAX = 2 + BODY_SYNC_TABLE_HEADER_BYTES + BODY_SYNC_TABLE_ENTRY_BYTES,
};

typedef struct sync_coop_seam {
    uint8_t kind;
    body_sync_table_entry_t entry; /* SPAWN */
    body_sync_id_t id;             /* UNBIND, CHARACTER */
    uint8_t seat;                  /* CHARACTER */
} sync_coop_seam_t;

/* The record's bytes, family byte first; 0 when `capacity` is short or the entry has a holder. */
uint32_t sync_coop_write_spawn(const body_sync_table_entry_t *entry, uint8_t *out, uint32_t capacity);
uint32_t sync_coop_write_unbind(body_sync_id_t id, uint8_t *out, uint32_t capacity);
uint32_t sync_coop_write_character(uint8_t seat, body_sync_id_t id, uint8_t *out, uint32_t capacity);

/* Parses a SEAM record's untrusted bytes, its family byte first. False with `why` on anything out
   of place: a size, a kind, a spawn the table check refuses against `limits` or that is not one
   entry of a template, an id with a slot past the world or generation zero, a seat past the
   session's. A spawn's rotation comes out a unit, as Box3D takes it. Never reads outside the
   bytes and never asserts. */
bool sync_coop_read_seam(const uint8_t *data, uint32_t size, const body_sync_table_limits_t *limits, sync_coop_seam_t *out, char *why,
                         size_t why_size);

#endif
