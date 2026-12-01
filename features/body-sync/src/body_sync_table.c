#include <math.h>
#include <stdio.h>
#include <string.h>

#include "body_sync_core.h"
#include "stub_wire.h"

static bool fail(char *why, size_t size, const char *what, body_sync_id_t id) {
    if (why && size > 0) {
        snprintf(why, size, "%s (body %u:%u)", what, (unsigned)body_sync_id_slot(id), (unsigned)body_sync_id_generation(id));
    }
    return false;
}

/* False for a rotation with no direction; Box3D takes only a unit within 20 float epsilons. */
static bool normalise(float q[4]) {
    float length = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(length > 0.0f) || !isfinite(length)) {
        return false;
    }
    for (int i = 0; i < 4; i++) {
        q[i] /= length;
    }
    return true;
}

static bool has(const uint64_t *bits, uint32_t i) { return (bits[i / 64] & (1ull << (i % 64))) != 0; }
static void put(uint64_t *bits, uint32_t i) { bits[i / 64] |= 1ull << (i % 64); }

uint32_t body_sync_table_write(const body_sync_t *host, uint8_t (*source)(void *context, body_sync_id_t id), void *context, uint8_t *out,
                               uint32_t capacity, char *why, size_t why_size) {
    if (!host || !source || !out) {
        fail(why, why_size, "no seam, source or buffer", BODY_SYNC_ID_NONE);
        return 0;
    }
    const sync_authority_t *auth = body_sync_core_authority(host);
    const body_sync_config_t *config = body_sync_core_config(host);
    stub_limits_t limits = {.max_speed = config->max_speed, .max_spin = config->max_spin};
    memcpy(limits.bounds_min, config->bounds_min, sizeof(limits.bounds_min));
    memcpy(limits.bounds_max, config->bounds_max, sizeof(limits.bounds_max));
    uint64_t named[BODY_SYNC_BODIES_MAX / 64] = {0};
    uint32_t count = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        const sync_authority_body_t *b = &auth->bodies[slot];
        if (b->bound && b3Body_IsValid(body_sync_body(host, body_sync_id_make(slot, b->generation)))) {
            put(named, slot);
            count++;
        }
    }
    if (capacity < BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES) {
        fail(why, why_size, "a table past the capacity", BODY_SYNC_ID_NONE);
        return 0;
    }
    /* Each body's holder, kept only where the table names that very id. */
    body_sync_id_t holder[BODY_SYNC_BODIES_MAX];
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        body_sync_authority_t a;
        holder[slot] = BODY_SYNC_ID_NONE;
        if (!has(named, slot) || !body_sync_authority(host, body_sync_id_make(slot, auth->bodies[slot].generation), &a) ||
            a.holder == BODY_SYNC_ID_NONE) {
            continue;
        }
        uint32_t at = body_sync_id_slot(a.holder);
        if (at != slot && at < BODY_SYNC_BODIES_MAX && has(named, at) && auth->bodies[at].generation == body_sync_id_generation(a.holder)) {
            holder[slot] = a.holder;
        }
    }
    /* A chain of holders that comes back to a body is cut there: the walk from the lowest slot of
       a loop returns to it first. */
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        body_sync_id_t at = holder[slot];
        for (uint32_t steps = 0; at != BODY_SYNC_ID_NONE && steps < count; steps++) {
            if (body_sync_id_slot(at) == slot) {
                holder[slot] = BODY_SYNC_ID_NONE;
                break;
            }
            at = holder[body_sync_id_slot(at)];
        }
    }
    uint32_t written = 0;
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        if (!has(named, slot)) {
            continue;
        }
        body_sync_id_t id = body_sync_id_make(slot, auth->bodies[slot].generation);
        b3BodyId body = body_sync_body(host, id);
        body_sync_authority_t a;
        body_sync_authority(host, id, &a);
        b3WorldTransform t = b3Body_GetTransform(body);
        b3Vec3 v = b3Body_GetLinearVelocity(body), w = b3Body_GetAngularVelocity(body);
        body_sync_table_entry_t e = {
            .id = id,
            .seat = a.seat,
            .number = a.number,
            .hold = a.hold,
            .holder = holder[slot],
            .flags = sync_authority_flags(auth, id),
            .base_kinematic = a.base_kinematic,
            .source = source(context, id),
            .position = {t.p.x, t.p.y, t.p.z},
            .rotation = {t.q.v.x, t.q.v.y, t.q.v.z, t.q.s},
            .velocity = {v.x, v.y, v.z},
            .angular = {w.x, w.y, w.z},
        };
        if (auth->plant_table_drops_hold) {
            e.hold = BODY_SYNC_HOLD_UNTIL_RELEASE;
            e.holder = BODY_SYNC_ID_NONE;
        }
        if (!stub_wire_limit_motion(&limits, e.position, e.rotation, e.velocity, e.angular) || !normalise(e.rotation)) {
            fail(why, why_size, "a pose not a number", id);
            return 0;
        }
        /* Encoded alone, then put in its place: the table needs no scratch the size of a world. */
        uint8_t one[BODY_SYNC_TABLE_HEADER_BYTES + BODY_SYNC_TABLE_ENTRY_BYTES];
        body_sync_table_encode(&e, 1, one, sizeof(one));
        memcpy(out + BODY_SYNC_TABLE_HEADER_BYTES + written * BODY_SYNC_TABLE_ENTRY_BYTES, one + BODY_SYNC_TABLE_HEADER_BYTES,
               BODY_SYNC_TABLE_ENTRY_BYTES);
        written++;
    }
    out[0] = BODY_SYNC_TABLE_VERSION;
    out[1] = (uint8_t)written;
    out[2] = (uint8_t)(written >> 8);
    return BODY_SYNC_TABLE_HEADER_BYTES + written * BODY_SYNC_TABLE_ENTRY_BYTES;
}

/* Entry `index` with its rotation a unit, as Box3D takes it: the check let it be off by its
   tolerance, and a length within that is never zero. */
static void entry_for_box3d(const uint8_t *data, uint32_t index, body_sync_table_entry_t *e) {
    body_sync_table_entry(data, index, e);
    normalise(e->rotation);
}

static void undo_spawns(const uint8_t *data, uint32_t count, const body_sync_table_world_t *world) {
    body_sync_table_entry_t e;
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry(data, i, &e);
        if (e.source != BODY_SYNC_TABLE_SCENE) {
            world->remove(world->context, e.id);
        }
    }
}

bool body_sync_table_apply(body_sync_t *joiner, const uint8_t *data, uint32_t size, const body_sync_table_world_t *world, char *why,
                           size_t why_size) {
    if (!joiner || !world || !world->spawn || !world->remove || !world->bind || !world->scene_id) {
        return fail(why, why_size, "no seam or world", BODY_SYNC_ID_NONE);
    }
    const body_sync_config_t *config = body_sync_core_config(joiner);
    const sync_authority_t *auth = body_sync_core_authority(joiner);
    if (config->seat == BODY_SYNC_SEAT_HOST) {
        return fail(why, why_size, "a host seam takes no table", BODY_SYNC_ID_NONE);
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        if (auth->bodies[slot].bound) {
            return fail(why, why_size, "a seam with a body bound", body_sync_id_make(slot, auth->bodies[slot].generation));
        }
    }
    body_sync_table_limits_t limits = {.seats = config->seats,
                                       .max_speed = config->max_speed,
                                       .max_spin = config->max_spin,
                                       .slots = world->slots,
                                       .spawn_base = world->spawn_base,
                                       .template_count = world->template_count,
                                       .context = world->context,
                                       .scene_id = world->scene_id};
    memcpy(limits.bounds_min, config->bounds_min, sizeof(limits.bounds_min));
    memcpy(limits.bounds_max, config->bounds_max, sizeof(limits.bounds_max));
    uint32_t count = 0;
    if (!body_sync_table_check(data, size, &limits, &count, why, why_size)) {
        return false;
    }
    void *context = world->context;
    body_sync_table_entry_t e;
    for (uint32_t i = 0; i < count; i++) {
        entry_for_box3d(data, i, &e);
        if (e.source == BODY_SYNC_TABLE_SCENE || b3Body_IsValid(world->spawn(context, &e))) {
            continue;
        }
        undo_spawns(data, i, world);
        return fail(why, why_size, "a spawn failed", e.id);
    }
    /* Every body as the world names it, tested as the seam binds it, before any of them changes.
       The test leaves its holder out: that binds before it, below. */
    b3BodyId bodies[BODY_SYNC_BODIES_MAX];
    uint8_t classes[BODY_SYNC_BODIES_MAX];
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry(data, i, &e);
        body_sync_class_t body_class = BODY_SYNC_CLASS_LIGHT;
        bodies[i] = b3_nullBodyId;
        bool named = world->bind(context, e.id, &bodies[i], &body_class);
        body_sync_bind_t test = {.body = bodies[i], .body_class = body_class, .authority = e.seat, .hold = e.hold, .flags = e.flags};
        if (!named || !body_sync_core_bindable(joiner, e.id, &test)) {
            undo_spawns(data, count, world);
            return fail(why, why_size, named ? "a body the seam cannot bind" : "the world has no body to bind", e.id);
        }
        classes[i] = (uint8_t)body_class;
    }
    uint64_t was_kinematic[BODY_SYNC_BODIES_MAX / 64] = {0};
    uint64_t bound[BODY_SYNC_BODIES_MAX / 64] = {0};
    for (uint32_t i = 0; i < count; i++) {
        if (b3Body_GetType(bodies[i]) == b3_kinematicBody) {
            put(was_kinematic, i);
        }
    }
    /* A holder binds before what it holds: the check refused every chain that closes, so each
       round binds at least one. */
    const char *refused = NULL;
    body_sync_id_t refused_id = BODY_SYNC_ID_NONE;
    for (uint32_t done = 0, progress = 1; done < count && progress && !refused;) {
        progress = 0;
        for (uint32_t i = 0; i < count && !refused; i++) {
            body_sync_table_entry(data, i, &e);
            body_sync_authority_t held_by;
            if (has(bound, i) || (e.holder != BODY_SYNC_ID_NONE && !body_sync_authority(joiner, e.holder, &held_by))) {
                continue;
            }
            b3Body_SetType(bodies[i], e.base_kinematic ? b3_kinematicBody : b3_dynamicBody);
            body_sync_bind_t bind = {
                .body = bodies[i],
                .body_class = (body_sync_class_t)classes[i],
                .authority = e.seat,
                .number = e.number,
                .hold = e.hold,
                .holder = e.holder,
                .flags = e.flags,
            };
            if (body_sync_bind(joiner, e.id, &bind) != BODY_SYNC_OK) {
                refused = body_sync_last_error(joiner);
                refused_id = e.id;
                break;
            }
            put(bound, i);
            done++;
            progress++;
        }
        if (!progress && done < count && !refused) {
            refused = "a chain of holders the seam cannot order";
        }
    }
    if (refused) {
        char text[192];
        snprintf(text, sizeof(text), "%s", refused); /* before an unbind below writes another error */
        for (uint32_t i = 0; i < count; i++) {
            body_sync_table_entry(data, i, &e);
            if (has(bound, i)) {
                body_sync_unbind(joiner, e.id);
            }
        }
        for (uint32_t i = 0; i < count; i++) {
            b3Body_SetType(bodies[i], has(was_kinematic, i) ? b3_kinematicBody : b3_dynamicBody);
        }
        undo_spawns(data, count, world);
        return fail(why, why_size, text, refused_id);
    }
    for (uint32_t i = 0; i < count; i++) {
        entry_for_box3d(data, i, &e);
        b3Body_SetTransform(bodies[i], (b3Vec3){e.position[0], e.position[1], e.position[2]},
                            (b3Quat){{e.rotation[0], e.rotation[1], e.rotation[2]}, e.rotation[3]});
        b3Body_SetLinearVelocity(bodies[i], (b3Vec3){e.velocity[0], e.velocity[1], e.velocity[2]});
        b3Body_SetAngularVelocity(bodies[i], (b3Vec3){e.angular[0], e.angular[1], e.angular[2]});
        /* One the world made asleep would hang where it is put; awake, it goes on as the host's
           does and sleeps again once it rests. */
        if (b3Body_GetType(bodies[i]) == b3_dynamicBody) {
            b3Body_SetAwake(bodies[i], true);
        }
    }
    uint64_t named[BODY_SYNC_BODIES_MAX / 64] = {0};
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry(data, i, &e);
        put(named, body_sync_id_slot(e.id));
    }
    for (uint32_t slot = 0; slot < world->spawn_base; slot++) {
        body_sync_id_t id = world->scene_id(context, slot);
        if (id != BODY_SYNC_ID_NONE && !has(named, slot)) {
            world->remove(context, id); /* gone on the host before the join */
        }
    }
    return true;
}
