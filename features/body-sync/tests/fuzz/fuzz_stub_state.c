/* The stub seam's state packet (stub_wire_read_state). Input: one byte that picks the seats
   (1 + b % 4), then the packet. Every field is raw, so an accepted packet written again is the
   same bytes, except a rotation, which the reader normalises: it keeps the direction sent
   within float rounding. */

#include "fuzz_common.h"
#include "stub_wire.h"

static const stub_limits_t LIMITS = {{-100.0f, -20.0f, -100.0f}, {100.0f, 60.0f, 100.0f}, 100.0f, 200.0f};
/* Fewer than a long input can name, so the body cap is reached too. */
enum { BODIES_MAX = 32, ROTATION_AT = 6 + 12, ROTATION_BYTES = 16 };

static stub_body_state_t first[BODIES_MAX], second[BODIES_MAX];
static uint8_t buffer[STUB_HEADER_BYTES + BODIES_MAX * STUB_BODY_BYTES];

static void put_all(const stub_body_state_t *bodies, uint32_t count) {
    stub_wire_put_header(buffer, (uint16_t)count);
    for (uint32_t i = 0; i < count; i++) {
        stub_wire_put_body(buffer + STUB_HEADER_BYTES + i * STUB_BODY_BYTES, &bodies[i]);
    }
}

static void write_seeds(void) {
    uint64_t rng = 0x5EED0002;
    static uint8_t seed_bytes[1 + sizeof(buffer)];
    for (uint32_t seed = 0; seed < 16; seed++) {
        uint32_t count = seed % 5;
        for (uint32_t i = 0; i < count; i++) {
            stub_body_state_t *b = &first[i];
            memset(b, 0, sizeof(*b));
            b->id = (uint32_t)(fuzz_rand(&rng) % STUB_SLOTS) | ((uint32_t)(1 + fuzz_rand(&rng) % 7) << 16);
            b->seat = (uint8_t)(fuzz_rand(&rng) % 4);
            b->number = (uint16_t)fuzz_rand(&rng);
            b->hold = (uint8_t)(fuzz_rand(&rng) % (STUB_HOLD_MAX + 1));
            b->holder = (fuzz_rand(&rng) & 1u) ? (uint32_t)(fuzz_rand(&rng) % STUB_SLOTS) | (1u << 16) : 0u;
            b->flags = (uint8_t)(fuzz_rand(&rng) & 0x0F);
            b->kinematic = fuzz_rand(&rng) & 1u;
            b->base_kinematic = fuzz_rand(&rng) & 1u;
            b->asleep = fuzz_rand(&rng) & 1u;
            b->locks = (uint8_t)(fuzz_rand(&rng) & STUB_LOCKS_ALL);
            b->data_size = (uint8_t)(fuzz_rand(&rng) % (STUB_DATA_MAX + 1));
            for (int k = 0; k < STUB_DATA_MAX; k++) {
                b->data[k] = k < b->data_size ? (uint8_t)fuzz_rand(&rng) : 0;
            }
            for (int k = 0; k < 3; k++) {
                b->position[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
                b->velocity[k] = (fuzz_unit(&rng) - 0.5f) * 100.0f;
                b->angular[k] = (fuzz_unit(&rng) - 0.5f) * 200.0f;
            }
            fuzz_quat(&rng, b->rotation);
            FUZZ_CHECK(stub_wire_limit(&LIMITS, b));
        }
        put_all(first, count);
        seed_bytes[0] = 3;
        memcpy(seed_bytes + 1, buffer, STUB_HEADER_BYTES + count * STUB_BODY_BYTES);
        fuzz_seed_write("stub_state", seed, seed_bytes, 1 + STUB_HEADER_BYTES + count * STUB_BODY_BYTES);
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
    if (size < 1 || size > UINT32_MAX) {
        return 0;
    }
    uint32_t seats = 1 + data[0] % 4;
    const uint8_t *packet = data + 1;
    uint32_t packet_size = (uint32_t)(size - 1);
    char error[128];
    uint32_t count = 0;
    if (!stub_wire_read_state(packet, packet_size, seats, &LIMITS, first, BODIES_MAX, &count, error, sizeof(error))) {
        FUZZ_CHECK(count == 0);
        return 0;
    }
    FUZZ_CHECK(count <= BODIES_MAX && packet_size == STUB_HEADER_BYTES + count * STUB_BODY_BYTES);
    for (uint32_t i = 0; i < count; i++) {
        const stub_body_state_t *b = &first[i];
        FUZZ_CHECK(b->seat < seats && b->hold <= STUB_HOLD_MAX && b->data_size <= STUB_DATA_MAX);
        for (int k = 0; k < 3; k++) {
            FUZZ_CHECK(b->position[k] >= LIMITS.bounds_min[k] && b->position[k] <= LIMITS.bounds_max[k]);
        }
        float n = b->rotation[0] * b->rotation[0] + b->rotation[1] * b->rotation[1] + b->rotation[2] * b->rotation[2] + b->rotation[3] * b->rotation[3];
        FUZZ_CHECK(fabsf(n - 1.0f) < 1e-5f);
    }
    put_all(first, count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = STUB_HEADER_BYTES + i * STUB_BODY_BYTES;
        FUZZ_CHECK(memcmp(buffer + at, packet + at, ROTATION_AT) == 0);
        FUZZ_CHECK(memcmp(buffer + at + ROTATION_AT + ROTATION_BYTES, packet + at + ROTATION_AT + ROTATION_BYTES,
                          STUB_BODY_BYTES - ROTATION_AT - ROTATION_BYTES) == 0);
    }
    FUZZ_CHECK(memcmp(buffer, packet, STUB_HEADER_BYTES) == 0);
    uint32_t again = 0;
    FUZZ_CHECK(stub_wire_read_state(buffer, packet_size, seats, &LIMITS, second, BODIES_MAX, &again, error, sizeof(error)));
    FUZZ_CHECK(again == count);
    /* The reader only normalises: the rotation read is the direction sent, within the float
       rounding of one normalisation (about 1e-7 rad; 1e-6 bounds it). */
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *sent = packet + STUB_HEADER_BYTES + i * STUB_BODY_BYTES + ROTATION_AT;
        float raw[4];
        for (int k = 0; k < 4; k++) {
            raw[k] = fuzz_get_f32(sent + 4 * k);
        }
        FUZZ_CHECK(fuzz_rotation_angle(first[i].rotation, raw) <= 1e-6);
    }
    return 0;
}
