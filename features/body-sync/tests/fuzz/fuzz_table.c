/* A late joiner's table (body_sync_table_check), the host's bytes a joiner takes before any of
   them touches its world. Input: the table itself, checked against a fixed joiner (64 slots,
   scene bodies of generation 1 below slot 8 but for slot 6, two templates). The verdict matches
   the rules body_sync_table.h states, read again here on their own; a table it takes encodes
   back to the same bytes, and the stub seam takes it into a Box3D world whole, with no assert. */

#include "features/body_sync/body_sync.h"
#include "features/body_sync/body_sync_table.h"
#include "fuzz_common.h"

enum { SEATS = 3, SLOTS = 64, BASE = 8, TEMPLATES = 2, JOINER = 2 };

static body_sync_id_t scene_id(void *context, uint32_t slot) {
    (void)context;
    return slot < BASE && slot != 6 ? body_sync_id_make(slot, 1) : BODY_SYNC_ID_NONE;
}

static const body_sync_table_limits_t LIMITS = {
    .seats = SEATS,
    .bounds_min = {-10.0f, -1.0f, -10.0f},
    .bounds_max = {10.0f, 5.0f, 10.0f},
    .max_speed = 30.0f,
    .max_spin = 40.0f,
    .slots = SLOTS,
    .spawn_base = BASE,
    .template_count = TEMPLATES,
    .scene_id = scene_id,
};

static body_sync_table_entry_t entries[SLOTS];
static uint8_t again[BODY_SYNC_TABLE_HEADER_BYTES + SLOTS * BODY_SYNC_TABLE_ENTRY_BYTES];

static void write_seeds(void) {
    uint64_t rng = 0x5EED0007;
    for (uint32_t seed = 0; seed < 16; seed++) {
        uint32_t count = 1 + seed % 12;
        for (uint32_t i = 0; i < count; i++) {
            body_sync_table_entry_t *e = &entries[i];
            memset(e, 0, sizeof(*e));
            bool scene = i < 6;
            uint32_t slot = scene ? i : BASE + i * 3u;
            e->id = body_sync_id_make(slot, scene ? 1u : (uint32_t)(1 + fuzz_rand(&rng) % 9));
            e->seat = (uint8_t)(fuzz_rand(&rng) % SEATS);
            e->number = (uint16_t)fuzz_rand(&rng);
            e->hold = (body_sync_hold_t)(fuzz_rand(&rng) % 3);
            /* odd seeds: everything held by body 0, or a chain where each holds the next */
            e->holder = (i > 0 && (seed & 1u)) ? entries[(seed & 2u) ? i - 1u : 0u].id : BODY_SYNC_ID_NONE;
            e->flags = (uint8_t)(fuzz_rand(&rng) & 0x0Fu);
            e->base_kinematic = fuzz_rand(&rng) & 1u;
            e->source = scene ? (uint8_t)BODY_SYNC_TABLE_SCENE : (uint8_t)(fuzz_rand(&rng) % TEMPLATES);
            for (int k = 0; k < 3; k++) {
                e->position[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
                e->velocity[k] = (fuzz_unit(&rng) - 0.5f) * 20.0f;
                e->angular[k] = (fuzz_unit(&rng) - 0.5f) * 20.0f;
            }
            fuzz_quat(&rng, e->rotation);
            /* off a unit by most of the tolerance: the joiner normalises it for Box3D */
            float off = 1.0f + (fuzz_unit(&rng) - 0.5f) * 1.8f * BODY_SYNC_TABLE_UNIT_TOLERANCE;
            for (int k = 0; k < 4; k++) {
                e->rotation[k] *= off;
            }
        }
        uint32_t size = body_sync_table_encode(entries, count, again, sizeof(again));
        FUZZ_CHECK(size > 0);
        FUZZ_CHECK(body_sync_table_check(again, size, &LIMITS, NULL, NULL, 0));
        fuzz_seed_write("table", seed, again, size);
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    if (fuzz_seed_dir()) {
        write_seeds();
        exit(0);
    }
    return 0;
}

static bool within(const float v[3], float limit) {
    float sum = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    return isfinite(sum) && sum <= limit * limit;
}

/* The rules of body_sync_table.h, read from the decoded entries alone. */
static bool predicted(const uint8_t *data, size_t size, uint32_t *count) {
    if (size < BODY_SYNC_TABLE_HEADER_BYTES || data[0] != BODY_SYNC_TABLE_VERSION) {
        return false;
    }
    uint32_t n = (uint32_t)data[1] | ((uint32_t)data[2] << 8);
    if (n > SLOTS || size != BODY_SYNC_TABLE_HEADER_BYTES + n * BODY_SYNC_TABLE_ENTRY_BYTES) {
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *at = data + BODY_SYNC_TABLE_HEADER_BYTES + i * BODY_SYNC_TABLE_ENTRY_BYTES;
        body_sync_table_entry_t *e = &entries[i];
        body_sync_table_entry(data, i, e);
        uint32_t slot = body_sync_id_slot(e->id);
        if (slot >= SLOTS || body_sync_id_generation(e->id) == 0 || e->seat >= SEATS || at[7] > BODY_SYNC_HOLD_UNTIL_REST ||
            (e->flags >> BODY_SYNC_FLAG_BITS) != 0 || (at[13] & ~1u) != 0 || e->holder == e->id) {
            return false;
        }
        for (uint32_t j = 0; j < i; j++) {
            if (body_sync_id_slot(entries[j].id) == slot) {
                return false;
            }
        }
        if (e->source == BODY_SYNC_TABLE_SCENE ? scene_id(NULL, slot) != e->id : (e->source >= TEMPLATES || slot < BASE)) {
            return false;
        }
        for (int k = 0; k < 3; k++) {
            if (!(e->position[k] >= LIMITS.bounds_min[k] && e->position[k] <= LIMITS.bounds_max[k])) {
                return false;
            }
        }
        float q = e->rotation[0] * e->rotation[0] + e->rotation[1] * e->rotation[1] + e->rotation[2] * e->rotation[2] + e->rotation[3] * e->rotation[3];
        if (!(fabsf(sqrtf(q) - 1.0f) <= BODY_SYNC_TABLE_UNIT_TOLERANCE) || !within(e->velocity, LIMITS.max_speed) ||
            !within(e->angular, LIMITS.max_spin)) {
            return false;
        }
    }
    /* A holder is a body named by its whole id, and the walk from any body over its holders ends
       within n steps: one longer has gone round a loop. */
    for (uint32_t i = 0; i < n; i++) {
        body_sync_id_t at = entries[i].id;
        for (uint32_t steps = 0;; steps++) {
            body_sync_id_t holder = BODY_SYNC_ID_NONE;
            for (uint32_t j = 0; j < n; j++) {
                holder = entries[j].id == at ? entries[j].holder : holder;
            }
            if (holder == BODY_SYNC_ID_NONE) {
                break;
            }
            bool named = false;
            for (uint32_t j = 0; j < n; j++) {
                named = named || entries[j].id == holder;
            }
            if (!named || steps >= n) {
                return false;
            }
            at = holder;
        }
    }
    *count = n;
    return true;
}

/* ---- the stub seam's apply, into a world made for each table taken ---- */

static b3WorldId world;
static b3BodyId bodies[SLOTS];

static b3BodyId make(uint32_t slot, const float p[3], const float q[4]) {
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.position = (b3Vec3){p[0], p[1], p[2]};
    d.rotation = (b3Quat){{q[0], q[1], q[2]}, q[3]};
    bodies[slot] = b3CreateBody(world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(bodies[slot], &shape, &cube.base);
    return bodies[slot];
}

static b3BodyId spawn(void *context, const body_sync_table_entry_t *e) {
    (void)context;
    return make(body_sync_id_slot(e->id), e->position, e->rotation);
}

static void remove_body(void *context, body_sync_id_t id) {
    (void)context;
    b3DestroyBody(bodies[body_sync_id_slot(id)]);
    bodies[body_sync_id_slot(id)] = b3_nullBodyId;
}

static bool bind(void *context, body_sync_id_t id, b3BodyId *body, body_sync_class_t *body_class) {
    (void)context;
    *body = bodies[body_sync_id_slot(id)];
    *body_class = BODY_SYNC_CLASS_LIGHT;
    return b3Body_IsValid(*body);
}

static void apply_on_the_stub(const uint8_t *data, size_t size, uint32_t count) {
    b3WorldDef def = b3DefaultWorldDef();
    world = b3CreateWorld(&def);
    memset(bodies, 0, sizeof(bodies));
    for (uint32_t slot = 0; slot < BASE; slot++) {
        if (scene_id(NULL, slot) != BODY_SYNC_ID_NONE) {
            make(slot, (const float[3]){(float)slot, 0.0f, 0.0f}, (const float[4]){0.0f, 0.0f, 0.0f, 1.0f});
        }
    }
    body_sync_config_t config = {.world = world,
                                 .seat = JOINER,
                                 .seats = SEATS,
                                 .tick_hz = 60,
                                 .bounds_min = {LIMITS.bounds_min[0], LIMITS.bounds_min[1], LIMITS.bounds_min[2]},
                                 .bounds_max = {LIMITS.bounds_max[0], LIMITS.bounds_max[1], LIMITS.bounds_max[2]},
                                 .max_speed = LIMITS.max_speed,
                                 .max_spin = LIMITS.max_spin,
                                 .state_budget = 1200};
    body_sync_t *seam = body_sync_create(&config);
    FUZZ_CHECK(seam != NULL);
    body_sync_table_world_t w = {.slots = SLOTS,
                                 .spawn_base = BASE,
                                 .template_count = TEMPLATES,
                                 .scene_id = scene_id,
                                 .spawn = spawn,
                                 .remove = remove_body,
                                 .bind = bind};
    char why[192];
    FUZZ_CHECK(body_sync_table_apply(seam, data, (uint32_t)size, &w, why, sizeof(why)));
    for (uint32_t i = 0; i < count; i++) {
        body_sync_authority_t a;
        FUZZ_CHECK(body_sync_authority(seam, entries[i].id, &a));
        FUZZ_CHECK(a.seat == entries[i].seat && a.number == entries[i].number && a.base_kinematic == entries[i].base_kinematic);
        FUZZ_CHECK(a.holder == entries[i].holder && a.hold == entries[i].hold);
        b3Quat q = b3Body_GetRotation(bodies[body_sync_id_slot(entries[i].id)]);
        FUZZ_CHECK(fabsf(q.v.x * q.v.x + q.v.y * q.v.y + q.v.z * q.v.z + q.s * q.s - 1.0f) < 1e-5f);
    }
    for (uint32_t slot = 0; slot < BASE; slot++) {
        bool named = false;
        for (uint32_t i = 0; i < count; i++) {
            named = named || body_sync_id_slot(entries[i].id) == slot;
        }
        FUZZ_CHECK(b3Body_IsValid(bodies[slot]) == named); /* the scene bodies the table lacks are gone */
    }
    body_sync_destroy(seam);
    b3DestroyWorld(world);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > sizeof(again)) {
        return 0;
    }
    uint32_t count = 0, expected = 0;
    char why[96];
    bool taken = body_sync_table_check(data, (uint32_t)size, &LIMITS, &count, why, sizeof(why));
    FUZZ_CHECK(taken == predicted(data, size, &expected));
    if (!taken) {
        return 0;
    }
    FUZZ_CHECK(count == expected && size == BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES);
    FUZZ_CHECK(body_sync_table_encode(entries, count, again, sizeof(again)) == size);
    FUZZ_CHECK(memcmp(again, data, size) == 0);
    apply_on_the_stub(data, size, count);
    return 0;
}
