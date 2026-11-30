/* The stand's own records (stand_record_decode): hits and impacts a guest claims, the host's
   verdicts, spawns, removals and cues. Input: one byte (bit 0: from the host), four bytes of
   the record's stamp, then the record after its family byte. An accepted record keeps every
   rule stand_logic.h states for its kind. Fields are raw, so it encodes again to the same
   bytes, except a spawn's rotation, which the decoder normalises: it keeps the direction sent
   within float rounding. */

#include "fuzz_common.h"
#include "stand_logic.h"

static const stand_limits_t LIMITS = {{-50.0f, -10.0f, -50.0f}, {50.0f, 40.0f, 50.0f}, STAND_MAX_SPEED, STAND_MAX_SPIN};
enum { HEADER = 5, BUFFER = 128, SPAWN_ROTATION_AT = 1 + 4 + 1 + 12 };

static uint32_t tick_of(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void write_seeds(void) {
    uint64_t rng = 0x5EED0004;
    uint8_t bytes[HEADER + BUFFER];
    const uint32_t stamp = 1000;
    for (uint32_t seed = 0; seed < 24; seed++) {
        stand_record_t r;
        memset(&r, 0, sizeof(r));
        r.type = (stand_record_type_t)(STAND_REC_HIT + seed % 6);
        r.target = (uint32_t)(fuzz_rand(&rng) % STAND_BODIES_MAX) | (1u << 16);
        r.body = ((r.target & 0xFFFFu) + 1u) % STAND_BODIES_MAX | (2u << 16);
        r.number = (uint16_t)fuzz_rand(&rng);
        r.action = (uint16_t)(fuzz_rand(&rng) % BODY_SYNC_SCENARIO_ACTIONS_MAX);
        r.accepted = (uint8_t)(fuzz_rand(&rng) & 1u);
        r.source = (uint8_t)(fuzz_rand(&rng) % BODY_SYNC_SCENE_TEMPLATES_MAX);
        r.speed = fuzz_unit(&rng) * STAND_MAX_SPEED;
        r.tick = stamp - (uint32_t)(fuzz_rand(&rng) % STAND_CONTACT_AGE_MAX_TICKS);
        r.cue = (uint16_t)(1 + fuzz_rand(&rng) % 65535);
        r.cue_origin = (uint8_t)(fuzz_rand(&rng) % BODY_SYNC_ENDPOINTS_MAX);
        r.cue_kind = (uint8_t)(STAND_CUE_HIT + fuzz_rand(&rng) % 2);
        for (int k = 0; k < 3; k++) {
            r.origin[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
            r.position[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
            r.velocity[k] = (fuzz_unit(&rng) - 0.5f) * 100.0f;
            r.angular[k] = (fuzz_unit(&rng) - 0.5f) * 200.0f;
        }
        fuzz_quat(&rng, r.rotation);
        uint8_t encoded[BUFFER];
        uint32_t size = stand_record_encode(&r, encoded, sizeof(encoded));
        FUZZ_CHECK(size > 1);
        bool from_host = r.type == STAND_REC_VERDICT || r.type == STAND_REC_SPAWN || r.type == STAND_REC_REMOVE || r.type == STAND_REC_CUE;
        bytes[0] = from_host ? 1u : 0u;
        bytes[1] = (uint8_t)stamp;
        bytes[2] = (uint8_t)(stamp >> 8);
        bytes[3] = 0;
        bytes[4] = 0;
        memcpy(bytes + HEADER, encoded + 1, size - 1);
        fuzz_seed_write("stand_record", seed, bytes, HEADER + size - 1);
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

static bool id_in_range(uint32_t id) { return (id & 0xFFFFu) < STAND_BODIES_MAX && (id >> 16) != 0; }

static bool in_bounds(const float p[3]) {
    for (int i = 0; i < 3; i++) {
        if (!(p[i] >= LIMITS.bounds_min[i] && p[i] <= LIMITS.bounds_max[i])) {
            return false;
        }
    }
    return true;
}

/* A length within `limit`, in double; the slack is the float rounding of the decoder's own sum. */
static bool length_in(const float v[3], float limit) {
    double sum = (double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2];
    return isfinite(sum) && sum <= (double)limit * limit * (1.0 + 1e-6);
}

/* What stand_logic.h promises of an accepted record, kind by kind. */
static void check_rules(const stand_record_t *r, const uint8_t *record, bool from_host, uint32_t stamp) {
    FUZZ_CHECK(r->type >= STAND_REC_HIT && r->type <= STAND_REC_CUE && id_in_range(r->target));
    bool host_type = r->type == STAND_REC_VERDICT || r->type == STAND_REC_SPAWN || r->type == STAND_REC_REMOVE || r->type == STAND_REC_CUE;
    FUZZ_CHECK(host_type == from_host);
    switch (r->type) {
    case STAND_REC_HIT:
        FUZZ_CHECK(in_bounds(r->origin) && r->action < BODY_SYNC_SCENARIO_ACTIONS_MAX);
        FUZZ_CHECK(stamp - r->tick <= STAND_CONTACT_AGE_MAX_TICKS);
        break;
    case STAND_REC_IMPACT:
        FUZZ_CHECK(id_in_range(r->body) && r->body != r->target);
        FUZZ_CHECK(isfinite(r->speed) && r->speed >= 0.0f && r->speed <= LIMITS.max_speed);
        FUZZ_CHECK(stamp - r->tick <= STAND_CONTACT_AGE_MAX_TICKS);
        break;
    case STAND_REC_VERDICT:
        FUZZ_CHECK(r->action < BODY_SYNC_SCENARIO_ACTIONS_MAX && r->accepted <= 1);
        break;
    case STAND_REC_SPAWN: {
        FUZZ_CHECK(r->source < BODY_SYNC_SCENE_TEMPLATES_MAX && in_bounds(r->position));
        FUZZ_CHECK(length_in(r->velocity, LIMITS.max_speed) && length_in(r->angular, LIMITS.max_spin));
        double n = 0.0;
        float raw[4];
        for (int k = 0; k < 4; k++) {
            n += (double)r->rotation[k] * r->rotation[k];
            raw[k] = fuzz_get_f32(record + SPAWN_ROTATION_AT + 4 * k);
        }
        /* Unit for Box3D, and the direction sent within the rounding of one normalisation. */
        FUZZ_CHECK(fabs(n - 1.0) < 1e-5);
        FUZZ_CHECK(fuzz_rotation_angle(r->rotation, raw) <= 1e-6);
        break;
    }
    case STAND_REC_REMOVE:
        break;
    case STAND_REC_CUE:
        FUZZ_CHECK(r->cue != 0 && r->cue_origin < BODY_SYNC_ENDPOINTS_MAX);
        FUZZ_CHECK(r->cue_kind >= STAND_CUE_HIT && r->cue_kind <= STAND_CUE_IMPACT);
        break;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < HEADER || size > UINT32_MAX) {
        return 0;
    }
    bool from_host = (data[0] & 1u) != 0;
    uint32_t stamp = tick_of(data + 1);
    const uint8_t *record = data + HEADER;
    uint32_t record_size = (uint32_t)(size - HEADER);
    char error[128];
    stand_record_t first, second;
    if (!stand_record_decode(record, record_size, from_host, stamp, &LIMITS, &first, error, sizeof(error))) {
        return 0;
    }
    check_rules(&first, record, from_host, stamp);
    uint8_t again[BUFFER];
    uint32_t again_size = stand_record_encode(&first, again, sizeof(again));
    FUZZ_CHECK(again_size == record_size + 1 && again[0] == STAND_FAMILY_STAND);
    if (first.type == STAND_REC_SPAWN) {
        FUZZ_CHECK(memcmp(again + 1, record, SPAWN_ROTATION_AT) == 0);
        FUZZ_CHECK(memcmp(again + 1 + SPAWN_ROTATION_AT + 16, record + SPAWN_ROTATION_AT + 16, record_size - SPAWN_ROTATION_AT - 16) == 0);
    } else {
        FUZZ_CHECK(memcmp(again + 1, record, record_size) == 0);
    }
    FUZZ_CHECK(stand_record_decode(again + 1, record_size, from_host, stamp, &LIMITS, &second, error, sizeof(error)));
    FUZZ_CHECK(second.type == first.type && second.target == first.target && second.tick == first.tick);
    return 0;
}
