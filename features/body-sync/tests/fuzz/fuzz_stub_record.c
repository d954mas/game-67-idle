/* The stub seam's authority records (stub_wire_read_record), the claims, releases and
   announcements that move a body between seats, and the host's word that it holds a rest. Input: one byte (bit 0: from the host; bits 1-2:
   seats - 1), then the record. Every field is raw, so an accepted record written again is the
   same bytes. */

#include "fuzz_common.h"
#include "stub_wire.h"

static void write_seeds(void) {
    uint64_t rng = 0x5EED0003;
    uint8_t bytes[1 + STUB_RECORD_BYTES_MAX];
    for (uint32_t seed = 0; seed < 18; seed++) {
        stub_record_t r;
        memset(&r, 0, sizeof(r));
        r.type = (stub_record_type_t)(STUB_REC_CLAIM + seed % 4);
        r.id = (uint32_t)(fuzz_rand(&rng) % STUB_SLOTS) | ((uint32_t)(1 + fuzz_rand(&rng) % 9) << 16);
        r.seat = (uint8_t)(fuzz_rand(&rng) % 4);
        r.number = (uint16_t)fuzz_rand(&rng);
        r.hold = (uint8_t)(fuzz_rand(&rng) % (STUB_HOLD_MAX + 1));
        r.sequence = (uint16_t)(1 + fuzz_rand(&rng) % 65535);
        r.holder = (seed & 4u) ? (uint32_t)(fuzz_rand(&rng) % STUB_SLOTS) | (1u << 16) : 0u;
        r.forced = (uint8_t)(fuzz_rand(&rng) & 1u);
        r.tick = (uint32_t)fuzz_rand(&rng);
        r.flags = (uint8_t)(fuzz_rand(&rng) & 0x0F);
        r.motion_known = fuzz_rand(&rng) & 1u;
        r.kinematic = fuzz_rand(&rng) & 1u;
        r.base_kinematic = fuzz_rand(&rng) & 1u;
        r.locks = (uint8_t)(fuzz_rand(&rng) & STUB_LOCKS_ALL);
        r.data_size = (uint8_t)(fuzz_rand(&rng) % (STUB_DATA_MAX + 1));
        for (int k = 0; k < r.data_size; k++) {
            r.data[k] = (uint8_t)fuzz_rand(&rng);
        }
        uint32_t size = stub_wire_put_record(&r, bytes + 1, STUB_RECORD_BYTES_MAX);
        FUZZ_CHECK(size > 0);
        bytes[0] = (uint8_t)((r.type == STUB_REC_ASSIGN || r.type == STUB_REC_REST ? 1u : 0u) | (3u << 1));
        fuzz_seed_write("stub_record", seed, bytes, size + 1);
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
    bool from_host = (data[0] & 1u) != 0;
    uint32_t seats = 1 + ((data[0] >> 1) & 3u);
    const uint8_t *record = data + 1;
    uint32_t record_size = (uint32_t)(size - 1);
    char error[128];
    stub_record_t first, second;
    if (!stub_wire_read_record(record, record_size, seats, from_host, &first, error, sizeof(error))) {
        return 0;
    }
    FUZZ_CHECK(record_size <= STUB_RECORD_BYTES_MAX && first.hold <= STUB_HOLD_MAX && first.data_size <= STUB_DATA_MAX);
    FUZZ_CHECK((first.type == STUB_REC_ASSIGN || first.type == STUB_REC_REST) == from_host);
    FUZZ_CHECK(first.type != STUB_REC_ASSIGN || first.seat < seats);
    FUZZ_CHECK(first.type != STUB_REC_CLAIM || first.sequence != 0); /* a claim always counts */
    uint8_t again[STUB_RECORD_BYTES_MAX];
    FUZZ_CHECK(stub_wire_put_record(&first, again, sizeof(again)) == record_size);
    FUZZ_CHECK(memcmp(again, record, record_size) == 0);
    FUZZ_CHECK(stub_wire_read_record(again, record_size, seats, from_host, &second, error, sizeof(error)));
    FUZZ_CHECK(second.type == first.type && second.id == first.id && second.sequence == first.sequence && second.number == first.number && second.tick == first.tick);
    return 0;
}
