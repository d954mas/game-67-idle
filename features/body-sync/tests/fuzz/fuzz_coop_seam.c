/* The adapter's SEAM records (sync_coop_read_seam), the host's bytes a guest reads before its
   world changes. Input: one record, family byte first, read against a fixed guest (32 slots,
   scene bodies of generation 1 below slot 8, one template, three seats). A record it takes is
   one of the three kinds with its exact size, and writes back to the same bytes but a spawn's
   rotation, which comes out a unit and turned no further than one normalisation rounds. */

#include <math.h>

#include "fuzz_common.h"
#include "sync_coop_wire.h"

enum { SEATS = 3, SLOTS = 32, BASE = 8 };

static body_sync_id_t scene_id(void *context, uint32_t slot) {
    (void)context;
    return slot < BASE ? body_sync_id_make(slot, 1) : BODY_SYNC_ID_NONE;
}

static const body_sync_table_limits_t LIMITS = {
    .seats = SEATS,
    .bounds_min = {-10.0f, -1.0f, -10.0f},
    .bounds_max = {10.0f, 5.0f, 10.0f},
    .max_speed = 30.0f,
    .max_spin = 40.0f,
    .slots = SLOTS,
    .spawn_base = BASE,
    .template_count = 1,
    .scene_id = scene_id,
};

static void write_seeds(void) {
    uint64_t rng = 0x5EED00C0;
    uint8_t out[SYNC_COOP_SEAM_MAX];
    for (uint32_t seed = 0; seed < 8; seed++) {
        body_sync_table_entry_t e = {
            .id = body_sync_id_make(BASE + seed, (uint32_t)(1 + fuzz_rand(&rng) % 9)),
            .seat = (uint8_t)(seed % SEATS),
            .number = (uint16_t)fuzz_rand(&rng),
            .source = 0,
        };
        for (int k = 0; k < 3; k++) {
            e.position[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
            e.velocity[k] = (fuzz_unit(&rng) - 0.5f) * 20.0f;
        }
        fuzz_quat(&rng, e.rotation);
        if (seed == 0) {
            /* Off unit within the check's tolerance: Box3D would assert on it as sent. */
            e.rotation[0] = e.rotation[1] = e.rotation[2] = 0.0f;
            e.rotation[3] = 1.0005f;
        }
        fuzz_seed_write("spawn", seed, out, sync_coop_write_spawn(&e, out, sizeof(out)));
        fuzz_seed_write("unbind", seed, out, sync_coop_write_unbind(e.id, out, sizeof(out)));
        fuzz_seed_write("character", seed, out, sync_coop_write_character((uint8_t)(seed % SEATS), seed & 1u ? e.id : BODY_SYNC_ID_NONE, out, sizeof(out)));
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
    if (size > SYNC_COOP_SEAM_MAX + 8u) {
        return 0;
    }
    sync_coop_seam_t r;
    char why[96];
    if (!sync_coop_read_seam(data, (uint32_t)size, &LIMITS, &r, why, sizeof(why))) {
        FUZZ_CHECK(why[0] != '\0');
        return 0;
    }
    uint8_t again[SYNC_COOP_SEAM_MAX];
    uint32_t written = 0;
    switch (r.kind) {
    case SYNC_COOP_SPAWN: {
        FUZZ_CHECK(r.entry.holder == BODY_SYNC_ID_NONE && r.entry.source != BODY_SYNC_TABLE_SCENE);
        FUZZ_CHECK(body_sync_id_slot(r.entry.id) < SLOTS && body_sync_id_generation(r.entry.id) != 0);
        body_sync_table_entry_t raw;
        body_sync_table_entry(data + 2, 0, &raw);
        double n = 0.0;
        for (int k = 0; k < 4; k++) {
            n += (double)r.entry.rotation[k] * r.entry.rotation[k];
        }
        FUZZ_CHECK(fabs(n - 1.0) < 1e-5);
        FUZZ_CHECK(fuzz_rotation_angle(r.entry.rotation, raw.rotation) <= 1e-6);
        memcpy(r.entry.rotation, raw.rotation, sizeof(raw.rotation));
        written = sync_coop_write_spawn(&r.entry, again, sizeof(again));
        break;
    }
    case SYNC_COOP_UNBIND:
        FUZZ_CHECK(body_sync_id_slot(r.id) < SLOTS && body_sync_id_generation(r.id) != 0);
        written = sync_coop_write_unbind(r.id, again, sizeof(again));
        break;
    case SYNC_COOP_CHARACTER:
        FUZZ_CHECK(r.seat < SEATS);
        written = sync_coop_write_character(r.seat, r.id, again, sizeof(again));
        break;
    default:
        FUZZ_CHECK(false); /* a kind the reader does not name */
    }
    FUZZ_CHECK(written == size && memcmp(again, data, size) == 0);
    return 0;
}
