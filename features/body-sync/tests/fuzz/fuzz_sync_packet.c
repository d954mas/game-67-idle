/* The real seam's state packet (sync_packet_read). Input: one byte that picks the seats
   (1 + b % BODY_SYNC_SEATS_MAX), then the packet. An accepted packet, written again by the
   real writer, reads back to the same records: every field exact, the rotation within the
   angle net_bits_quat_error promises at its width (the codec does not promise the same bits). */

#include "fuzz_common.h"
#include "sync_codec.h"

static const sync_limits_t LIMITS = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};
/* Fewer than a world holds, so a long packet also meets the record cap. */
enum { RECORDS_MAX = 128, BUFFER_BYTES = RECORDS_MAX * (BODY_SYNC_RECORD_MAX + 1) + 16 };

static sync_codec_t codec;
static sync_record_t first[RECORDS_MAX], second[RECORDS_MAX];
static uint8_t buffer[BUFFER_BYTES];

static void same_record(const sync_record_t *a, const sync_record_t *b) {
    FUZZ_CHECK(a->origin.relayed == b->origin.relayed && a->origin.seat == b->origin.seat && a->origin.age == b->origin.age &&
               a->origin.number == b->origin.number);
    FUZZ_CHECK(a->slot == b->slot && a->generation_low == b->generation_low && a->sim == b->sim && a->at_rest == b->at_rest);
    for (int i = 0; i < 3; i++) {
        FUZZ_CHECK(fuzz_same_float(a->position[i], b->position[i]));
        FUZZ_CHECK(fuzz_same_float(a->velocity[i], b->velocity[i]));
        FUZZ_CHECK(fuzz_same_float(a->angular[i], b->angular[i]));
    }
    /* One more write and read of the rotation turns it no further than the codec's bound at its
       width (net_bits_quat_error); 1e-6 rad is the float rounding of the read itself. */
    double bound = (double)net_bits_quat_error(a->sim ? SYNC_SIM_QUAT_BITS : SYNC_COPY_QUAT_BITS) + 1e-6;
    FUZZ_CHECK(fuzz_rotation_angle(a->rotation, b->rotation) <= bound);
    const sync_rare_t *x = &a->rare, *y = &b->rare;
    FUZZ_CHECK(x->groups == y->groups && x->kinematic == y->kinematic && x->base_kinematic == y->base_kinematic && x->locks == y->locks && x->flags == y->flags);
    FUZZ_CHECK(x->seat == y->seat && x->number == y->number && x->hold == y->hold);
    FUZZ_CHECK(x->holder_slot == y->holder_slot && x->holder_generation_low == y->holder_generation_low);
    FUZZ_CHECK(x->data_size == y->data_size && x->data_size <= SYNC_DATA_MAX && memcmp(x->data, y->data, x->data_size) == 0);
}

static void within_limits(const sync_record_t *r, uint8_t seats) {
    FUZZ_CHECK(r->slot < BODY_SYNC_BODIES_MAX && r->generation_low <= SYNC_GEN_MASK);
    for (int i = 0; i < 3; i++) {
        FUZZ_CHECK(r->position[i] >= LIMITS.bounds_min[i] && r->position[i] <= LIMITS.bounds_max[i]);
    }
    float v2 = r->velocity[0] * r->velocity[0] + r->velocity[1] * r->velocity[1] + r->velocity[2] * r->velocity[2];
    float w2 = r->angular[0] * r->angular[0] + r->angular[1] * r->angular[1] + r->angular[2] * r->angular[2];
    FUZZ_CHECK(v2 <= LIMITS.max_speed * LIMITS.max_speed && w2 <= LIMITS.max_spin * LIMITS.max_spin);
    float n = r->rotation[0] * r->rotation[0] + r->rotation[1] * r->rotation[1] + r->rotation[2] * r->rotation[2] + r->rotation[3] * r->rotation[3];
    FUZZ_CHECK(fabsf(n - 1.0f) < 1e-3f);
    FUZZ_CHECK(!r->origin.relayed || r->origin.seat < seats);
    FUZZ_CHECK(!(r->rare.groups & SYNC_RARE_AUTHORITY) || (r->rare.seat < seats && r->rare.hold <= BODY_SYNC_HOLD_UNTIL_SETTLED));
}

static void write_seeds(void) {
    uint64_t rng = 0x5EED0001;
    for (uint32_t seed = 0; seed < 24; seed++) {
        sync_packet_writer_t w;
        buffer[0] = (uint8_t)(BODY_SYNC_SEATS_MAX - 1);
        sync_packet_begin(&w, buffer + 1, sizeof(buffer) - 1);
        uint32_t count = 1 + seed % 6;
        for (uint32_t i = 0; i < count; i++) {
            sync_record_t r;
            memset(&r, 0, sizeof(r));
            r.slot = (uint16_t)(fuzz_rand(&rng) % BODY_SYNC_BODIES_MAX);
            r.generation_low = (uint8_t)(fuzz_rand(&rng) & SYNC_GEN_MASK);
            r.sim = (seed + i) & 1u;
            r.at_rest = (fuzz_rand(&rng) % 4u) == 0;
            for (int k = 0; k < 3; k++) {
                r.position[k] = LIMITS.bounds_min[k] + fuzz_unit(&rng) * (LIMITS.bounds_max[k] - LIMITS.bounds_min[k]);
                r.velocity[k] = (fuzz_unit(&rng) - 0.5f) * 80.0f;
                r.angular[k] = (fuzz_unit(&rng) - 0.5f) * 150.0f;
            }
            fuzz_quat(&rng, r.rotation);
            r.rare.groups = (uint8_t)((seed * 7u + i) & SYNC_RARE_ALL);
            r.rare.kinematic = fuzz_rand(&rng) & 1u;
            r.rare.base_kinematic = fuzz_rand(&rng) & 1u;
            r.rare.locks = (uint8_t)(fuzz_rand(&rng) & 0x3Fu);
            r.rare.flags = (uint8_t)(fuzz_rand(&rng) & 0x0Fu);
            r.rare.seat = (uint8_t)(fuzz_rand(&rng) % BODY_SYNC_SEATS_MAX);
            r.rare.number = (uint16_t)fuzz_rand(&rng);
            r.rare.hold = (uint8_t)(fuzz_rand(&rng) % (BODY_SYNC_HOLD_UNTIL_SETTLED + 1u));
            r.rare.holder_slot = (fuzz_rand(&rng) & 1u) ? (uint16_t)(fuzz_rand(&rng) % BODY_SYNC_BODIES_MAX) : BODY_SYNC_BODIES_MAX;
            r.rare.holder_generation_low = r.rare.holder_slot < BODY_SYNC_BODIES_MAX ? (uint8_t)(fuzz_rand(&rng) & SYNC_GEN_MASK) : 0;
            r.rare.data_size = (uint8_t)(fuzz_rand(&rng) % (SYNC_DATA_MAX + 1u));
            for (uint8_t k = 0; k < r.rare.data_size; k++) {
                r.rare.data[k] = (uint8_t)fuzz_rand(&rng);
            }
            if (fuzz_rand(&rng) & 1u) {
                r.origin = (sync_origin_t){.relayed = true, .seat = (uint8_t)(fuzz_rand(&rng) % BODY_SYNC_SEATS_MAX),
                                           .age = (uint8_t)(fuzz_rand(&rng) % (SYNC_RELAY_AGE_MAX + 1u))};
            }
            /* The ownership stamp in both forms: 0 in one bit, else the bit and 16, at both ends. */
            const uint16_t stamps[4] = {0, 1, UINT16_MAX, (uint16_t)fuzz_rand(&rng)};
            r.origin.number = stamps[(seed + i) % 4u];
            FUZZ_CHECK(sync_codec_limit(&codec, &r));
            FUZZ_CHECK(sync_packet_add(&w, &codec, &r));
        }
        uint32_t size = sync_packet_finish(&w);
        FUZZ_CHECK(size > 0);
        fuzz_seed_write("sync_packet", seed, buffer, size + 1);
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    FUZZ_CHECK(sync_codec_init(&codec, &LIMITS));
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
    uint8_t seats = (uint8_t)(1 + data[0] % BODY_SYNC_SEATS_MAX);
    char error[128];
    uint32_t count = 0;
    if (!sync_packet_read(&codec, seats, data + 1, (uint32_t)(size - 1), first, RECORDS_MAX, &count, error, sizeof(error))) {
        FUZZ_CHECK(count == 0);
        return 0;
    }
    FUZZ_CHECK(count <= RECORDS_MAX);
    if (count == 0) {
        return 0;
    }
    sync_packet_writer_t w;
    sync_packet_begin(&w, buffer, sizeof(buffer));
    for (uint32_t i = 0; i < count; i++) {
        within_limits(&first[i], seats);
        FUZZ_CHECK(sync_packet_add(&w, &codec, &first[i]));
    }
    uint32_t written = sync_packet_finish(&w);
    FUZZ_CHECK(written > 0);
    uint32_t again = 0;
    FUZZ_CHECK(sync_packet_read(&codec, seats, buffer, written, second, RECORDS_MAX, &again, error, sizeof(error)));
    FUZZ_CHECK(again == count);
    for (uint32_t i = 0; i < count; i++) {
        same_record(&first[i], &second[i]);
    }
    return 0;
}
