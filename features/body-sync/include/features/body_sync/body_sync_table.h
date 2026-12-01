#ifndef FEATURES_BODY_SYNC_BODY_SYNC_TABLE_H
#define FEATURES_BODY_SYNC_BODY_SYNC_TABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "features/body_sync/body_sync_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A late joiner's table: every body the host's seam has bound, as the joiner must bind it before
   it plays a state (body_sync_table_write and body_sync_table_apply in body_sync.h). Its bytes
   are the host's and untrusted: body_sync_table_check reads the whole of it, needs no Box3D and
   changes nothing, so a joiner refuses a table before any of it touches its world.

   Bytes: version 1, count 2, then per body, little-endian: id 4, seat 1, number 2, hold 1,
   holder 4, flags 1, motion 1 (bit 0: a kinematic base), source 1 (BODY_SYNC_TABLE_SCENE or a
   template), then 13 floats: position, rotation (x y z w), velocity, spin. */

enum {
    BODY_SYNC_TABLE_VERSION = 2,
    BODY_SYNC_TABLE_SCENE = 0xFF, /* source: a body of the scene, never spawned */
    BODY_SYNC_TABLE_HEADER_BYTES = 3,
    BODY_SYNC_TABLE_ENTRY_BYTES = 15 + 13 * 4,
    BODY_SYNC_TABLE_MAX = BODY_SYNC_TABLE_HEADER_BYTES + BODY_SYNC_BODIES_MAX * BODY_SYNC_TABLE_ENTRY_BYTES,
};

typedef struct body_sync_table_entry {
    body_sync_id_t id;
    uint8_t seat;
    uint16_t number;
    body_sync_hold_t hold;
    body_sync_id_t holder; /* BODY_SYNC_ID_NONE, or a body the table names */
    uint8_t flags;
    bool base_kinematic;
    uint8_t source; /* BODY_SYNC_TABLE_SCENE, or the template a spawned body was made from */
    float position[3];
    float rotation[4];
    float velocity[3];
    float angular[3];
} body_sync_table_entry_t;

/* What the joiner's world and seam hold a table to. */
typedef struct body_sync_table_limits {
    uint32_t seats; /* the session's, the host's included */
    float bounds_min[3];
    float bounds_max[3];
    float max_speed;
    float max_spin;
    uint32_t slots;          /* the joiner's world has slots 0..slots-1, at most BODY_SYNC_BODIES_MAX */
    uint32_t spawn_base;     /* scene bodies lie below it, spawned ones at or above */
    uint32_t template_count; /* spawn sources 0..template_count-1 */
    void *context;
    /* The joiner's own body of the scene in `slot` (below spawn_base): its id, or
       BODY_SYNC_ID_NONE when it has none there that a seam binds (a static body). */
    body_sync_id_t (*scene_id)(void *context, uint32_t slot);
} body_sync_table_limits_t;

/* The table's bytes for `count` entries, or 0 when they do not fit `capacity`. */
uint32_t body_sync_table_encode(const body_sync_table_entry_t *entries, uint32_t count, uint8_t *out, uint32_t capacity);

/* True when the whole table is in place, its body count in *count. False on the first field out
   of place, named in `why`: a size; a version; a slot past the joiner's world, a generation 0, a
   body named twice; a seat past the session's; a hold past BODY_SYNC_HOLD_UNTIL_REST; a holder
   the table does not name, or the body itself; flags past BODY_SYNC_FLAG_BITS; motion bits past
   bit 0; a scene body the joiner lacks or one below spawn_base under another id; a spawn below
   spawn_base or of a template past the count; a position past the bounds, a rotation not a
   unit, a speed or a spin past its limit, a value not a number. Never reads outside the bytes
   and never asserts. */
bool body_sync_table_check(const uint8_t *data, uint32_t size, const body_sync_table_limits_t *limits, uint32_t *count, char *why,
                           size_t why_size);

/* Entry `index` of a table body_sync_table_check took. */
void body_sync_table_entry(const uint8_t *data, uint32_t index, body_sync_table_entry_t *out);

#ifdef __cplusplus
}
#endif

#endif
