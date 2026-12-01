#include <stdio.h>
#include <string.h>

#include "body_sync_core.h"

uint32_t body_sync_table_write(const body_sync_t *host, uint8_t (*source)(void *context, body_sync_id_t id), void *context, uint8_t *out,
                               uint32_t capacity) {
    if (!host || !source || !out || capacity < BODY_SYNC_TABLE_HEADER_BYTES) {
        return 0;
    }
    const sync_authority_t *auth = body_sync_core_authority(host);
    uint32_t count = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        const sync_authority_body_t *b = &auth->bodies[slot];
        if (!b->bound) {
            continue;
        }
        body_sync_id_t id = body_sync_id_make(slot, b->generation);
        b3BodyId body = body_sync_body(host, id);
        body_sync_authority_t a;
        if (!b3Body_IsValid(body) || !body_sync_authority(host, id, &a)) {
            continue;
        }
        if (capacity < BODY_SYNC_TABLE_HEADER_BYTES + (count + 1u) * BODY_SYNC_TABLE_ENTRY_BYTES) {
            return 0;
        }
        body_sync_table_entry_t entry, *e = &entry;
        b3WorldTransform t = b3Body_GetTransform(body);
        b3Vec3 v = b3Body_GetLinearVelocity(body), w = b3Body_GetAngularVelocity(body);
        *e = (body_sync_table_entry_t){
            .id = id,
            .seat = a.seat,
            .number = a.number,
            .hold = a.hold,
            .holder = a.holder,
            .flags = sync_authority_flags(auth, id),
            .base_kinematic = a.base_kinematic,
            .source = source(context, id),
            .position = {t.p.x, t.p.y, t.p.z},
            .rotation = {t.q.v.x, t.q.v.y, t.q.v.z, t.q.s},
            .velocity = {v.x, v.y, v.z},
            .angular = {w.x, w.y, w.z},
        };
        /* Encoded alone, then put in its place: the table needs no scratch the size of a world. */
        uint8_t one[BODY_SYNC_TABLE_HEADER_BYTES + BODY_SYNC_TABLE_ENTRY_BYTES];
        body_sync_table_encode(e, 1, one, sizeof(one));
        memcpy(out + BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES, one + BODY_SYNC_TABLE_HEADER_BYTES, BODY_SYNC_TABLE_ENTRY_BYTES);
        count++;
    }
    out[0] = BODY_SYNC_TABLE_VERSION;
    out[1] = (uint8_t)count;
    out[2] = (uint8_t)(count >> 8);
    return BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES;
}

static bool fail(char *why, size_t size, const char *what, body_sync_id_t id) {
    if (why && size > 0) {
        snprintf(why, size, "%s (body %u:%u)", what, (unsigned)body_sync_id_slot(id), (unsigned)body_sync_id_generation(id));
    }
    return false;
}

bool body_sync_table_apply(body_sync_t *joiner, const uint8_t *data, uint32_t size, const body_sync_table_world_t *world, char *why,
                           size_t why_size) {
    uint32_t count = 0;
    if (!joiner || !world || !world->spawn || !world->remove || !world->bind) {
        return fail(why, why_size, "no seam or world", BODY_SYNC_ID_NONE);
    }
    if (!body_sync_table_check(data, size, &world->limits, &count, why, why_size)) {
        return false;
    }
    void *context = world->limits.context;
    body_sync_table_entry_t e;
    /* Spawns before removals: a spawn that fails leaves the world as it was. */
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry(data, i, &e);
        if (e.source == BODY_SYNC_TABLE_SCENE || b3Body_IsValid(world->spawn(context, &e))) {
            continue;
        }
        body_sync_id_t failed = e.id;
        for (uint32_t j = 0; j < i; j++) {
            body_sync_table_entry(data, j, &e);
            if (e.source != BODY_SYNC_TABLE_SCENE) {
                world->remove(context, e.id);
            }
        }
        return fail(why, why_size, "a spawn failed", failed);
    }
    uint64_t named[BODY_SYNC_BODIES_MAX / 64] = {0};
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry(data, i, &e);
        uint32_t slot = body_sync_id_slot(e.id);
        named[slot / 64] |= 1ull << (slot % 64);
    }
    for (uint32_t slot = 0; slot < world->limits.spawn_base; slot++) {
        body_sync_id_t id = world->limits.scene_id(context, slot);
        if (id != BODY_SYNC_ID_NONE && !(named[slot / 64] & (1ull << (slot % 64)))) {
            world->remove(context, id); /* gone on the host before the join */
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry(data, i, &e);
        b3BodyId body = b3_nullBodyId;
        body_sync_class_t body_class = BODY_SYNC_CLASS_LIGHT;
        if (!world->bind(context, e.id, &body, &body_class) || !b3Body_IsValid(body)) {
            return fail(why, why_size, "the world has no body to bind", e.id);
        }
        b3Body_SetType(body, e.base_kinematic ? b3_kinematicBody : b3_dynamicBody);
        b3Body_SetTransform(body, (b3Vec3){e.position[0], e.position[1], e.position[2]},
                            (b3Quat){{e.rotation[0], e.rotation[1], e.rotation[2]}, e.rotation[3]});
        b3Body_SetLinearVelocity(body, (b3Vec3){e.velocity[0], e.velocity[1], e.velocity[2]});
        b3Body_SetAngularVelocity(body, (b3Vec3){e.angular[0], e.angular[1], e.angular[2]});
        body_sync_bind_t bind = {
            .body = body,
            .body_class = body_class,
            .authority = e.seat,
            .number = e.number,
            .hold = e.hold,
            .holder = e.holder,
            .flags = e.flags,
        };
        if (body_sync_bind(joiner, e.id, &bind) != BODY_SYNC_OK) {
            return fail(why, why_size, body_sync_last_error(joiner), e.id);
        }
    }
    return true;
}
