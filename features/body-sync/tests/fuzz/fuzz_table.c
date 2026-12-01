/* A late joiner's table (body_sync_table_check), the host's bytes a joiner takes before any of
   them touches its world. Input: the table itself, checked against a fixed joiner (64 slots,
   scene bodies of generation 1 below slot 8 but for slot 6, two templates). A table it takes holds
   every rule body_sync_table.h states and encodes back to the same bytes. */

#include "features/body_sync/body_sync_table.h"
#include "fuzz_common.h"

enum { SEATS = 3, SLOTS = 64, BASE = 8, TEMPLATES = 2 };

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
            e->holder = (i > 0 && (seed & 1u)) ? entries[0].id : BODY_SYNC_ID_NONE;
            e->flags = (uint8_t)(fuzz_rand(&rng) & 0x0Fu);
            e->base_kinematic = fuzz_rand(&rng) & 1u;
            e->source = scene ? (uint8_t)BODY_SYNC_TABLE_SCENE : (uint8_t)(fuzz_rand(&rng) % TEMPLATES);
            for (int k = 0; k < 3; k++) {
                e->position[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
                e->velocity[k] = (fuzz_unit(&rng) - 0.5f) * 20.0f;
                e->angular[k] = (fuzz_unit(&rng) - 0.5f) * 20.0f;
            }
            fuzz_quat(&rng, e->rotation);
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

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > sizeof(again)) {
        return 0;
    }
    uint32_t count = 0;
    char why[96];
    if (!body_sync_table_check(data, (uint32_t)size, &LIMITS, &count, why, sizeof(why))) {
        return 0;
    }
    FUZZ_CHECK(count <= SLOTS && size == BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES);
    uint64_t named[1] = {0};
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry_t *e = &entries[i];
        body_sync_table_entry(data, i, e);
        uint32_t slot = body_sync_id_slot(e->id);
        FUZZ_CHECK(slot < SLOTS && body_sync_id_generation(e->id) != 0 && !(named[0] & (1ull << slot)));
        named[0] |= 1ull << slot;
        FUZZ_CHECK(e->seat < SEATS && e->hold <= BODY_SYNC_HOLD_UNTIL_REST && (e->flags >> BODY_SYNC_FLAG_BITS) == 0);
        FUZZ_CHECK(e->source == BODY_SYNC_TABLE_SCENE ? scene_id(NULL, slot) == e->id : (e->source < TEMPLATES && slot >= BASE));
        for (int k = 0; k < 3; k++) {
            FUZZ_CHECK(e->position[k] >= LIMITS.bounds_min[k] && e->position[k] <= LIMITS.bounds_max[k]);
        }
        float v = e->velocity[0] * e->velocity[0] + e->velocity[1] * e->velocity[1] + e->velocity[2] * e->velocity[2];
        float w = e->angular[0] * e->angular[0] + e->angular[1] * e->angular[1] + e->angular[2] * e->angular[2];
        FUZZ_CHECK(v <= LIMITS.max_speed * LIMITS.max_speed && w <= LIMITS.max_spin * LIMITS.max_spin);
        float q = e->rotation[0] * e->rotation[0] + e->rotation[1] * e->rotation[1] + e->rotation[2] * e->rotation[2] + e->rotation[3] * e->rotation[3];
        FUZZ_CHECK(q > 0.99f && q < 1.01f);
    }
    for (uint32_t i = 0; i < count; i++) {
        body_sync_id_t holder = entries[i].holder;
        FUZZ_CHECK(holder == BODY_SYNC_ID_NONE || (holder != entries[i].id && (named[0] & (1ull << body_sync_id_slot(holder)))));
    }
    FUZZ_CHECK(body_sync_table_encode(entries, count, again, sizeof(again)) == size);
    FUZZ_CHECK(memcmp(again, data, size) == 0);
    return 0;
}
