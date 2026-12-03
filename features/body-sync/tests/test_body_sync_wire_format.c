/* The seam's byte layouts, watched: the real seam's state records, the stub's state packet, the
   reliable records both seams send, and a late joiner's table. Every sample is legal and its own
   reader takes it; the digest covers the bytes and then the fields read back, so a change on
   either side shows. Samples put each field at its legal maximum and at distinct middle values,
   walk every flag and lock bit and every boolean alone, and reach the largest legal count.
   Each digest is a golden keyed by the version that format's reader checks. */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync_table.h"
#include "features/body_sync/body_sync_types.h"
#include "features/test_goldens/test_goldens.h"
#include "stub_wire.h"
#include "sync_codec.h"
#include "sync_wire_key.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

#define RERECORD "GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R wire_format"

static uint64_t digest;

/* FNV-1a 64 over each sample's length, then its bytes, so where one sample ends counts too. */
static void take(const void *data, uint32_t size) {
    const uint8_t *bytes = data;
    uint8_t length[4] = {(uint8_t)size, (uint8_t)(size >> 8), (uint8_t)(size >> 16), (uint8_t)(size >> 24)};
    for (int part = 0; part < 2; part++) {
        const uint8_t *at = part == 0 ? length : bytes;
        const uint32_t count = part == 0 ? 4U : size;
        for (uint32_t i = 0; i < count; i++) {
            digest = (digest ^ at[i]) * 0x100000001B3ULL;
        }
    }
}

static void take_u32(uint32_t value) {
    const uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    take(bytes, 4);
}

/* A decoded float by its bits: a grid that moves by a fraction of a step shows here. */
static void take_floats(const float *values, int count) {
    for (int i = 0; i < count; i++) {
        uint32_t bits;
        memcpy(&bits, &values[i], sizeof(bits));
        take_u32(bits);
    }
}

static bool recording(void) {
    const char *flag = getenv("GAME_UPDATE_GOLDENS");
    return flag && flag[0] != '\0' && strcmp(flag, "0") != 0;
}

/* The golden library's own message for a missing key names a game's command; a feature's bank
   records through ctest. */
static bool bank_has(const char *bank, const char *key) {
    const char *dir = getenv("GAME_GOLDENS_DIR");
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.golden", dir && dir[0] ? dir : "tests/goldens", bank);
    FILE *file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    char line[512];
    const size_t length = strlen(key);
    bool found = false;
    while (!found && fgets(line, sizeof(line), file)) {
        found = strncmp(line, key, length) == 0 && (line[length] == ' ' || line[length] == '=');
    }
    fclose(file);
    return found;
}

static void check_digest(const char *format, const char *constant, uint32_t version) {
    char key[128], message[512];
    snprintf(key, sizeof(key), "%s_v%u", format, version);
    if (!recording() && !bank_has("wire_format", key)) {
        snprintf(message, sizeof(message), "no layout recorded for %s (%s = %u): record it with: %s", format, constant, version, RERECORD);
        TEST_FAIL_MESSAGE(message);
    }
    if (test_golden_u64("wire_format", key, digest) != digest) {
        snprintf(message, sizeof(message), "the %s layout changed under %s = %u: bump %s, then re-record with: %s", format, constant, version, constant, RERECORD);
        TEST_FAIL_MESSAGE(message);
    }
}

static const float FULL_POSITION[3] = {40.0f, 50.0f, 40.0f}, MIDDLE_POSITION[3] = {12.5f, -3.25f, 27.75f};
static const float FULL_ROTATION[4] = {0.5f, 0.5f, 0.5f, 0.5f}, MIDDLE_ROTATION[4] = {0.1825742f, 0.3651484f, 0.5477226f, 0.7302967f};
static const float FULL_VELOCITY[3] = {100.0f, 0.0f, 0.0f}, MIDDLE_VELOCITY[3] = {7.5f, -2.25f, 11.0f};
static const float FULL_SPIN[3] = {0.0f, 200.0f, 0.0f}, MIDDLE_SPIN[3] = {-4.0f, 9.5f, 1.75f};
enum { FLAGS_ALL = (1U << BODY_SYNC_FLAG_BITS) - 1U, LOCKS_ALL = 0x3F };

/* Fine values: every component has bits set in the low half of its mantissa, so a writer that
   kept only a float's upper half would show. */
static const float FINE_POSITION[3] = {12.345678f, -3.3333333f, 27.777777f};
static const float FINE_VELOCITY[3] = {7.1234567f, -2.7182817f, 11.111111f};
static const float FINE_SPIN[3] = {-4.4444447f, 9.876543f, 1.4142135f};

/* A unit rotation whose largest component is `largest`, so the smallest-three writer drops that
   one: the selectors 0..3 each show. */
static void fine_rotation(int largest, float out[4]) {
    const float others[4] = {0.1f, 0.2f, 0.3f, 0.15f};
    float norm = 0.0f;
    for (int i = 0; i < 4; i++) {
        out[i] = i == largest ? 0.9f : others[i];
        norm += out[i] * out[i];
    }
    for (int i = 0; i < 4; i++) {
        out[i] /= sqrtf(norm);
    }
}

static void assert_fine(const float *values, int count) {
    for (int i = 0; i < count; i++) {
        uint32_t bits;
        memcpy(&bits, &values[i], sizeof(bits));
        TEST_ASSERT_TRUE_MESSAGE((bits & 0xFFFFU) != 0, "a fine sample has an empty low mantissa half");
    }
}

static void fine_vectors(int largest, float position[3], float rotation[4], float velocity[3], float spin[3]) {
    memcpy(position, FINE_POSITION, sizeof(FINE_POSITION));
    memcpy(velocity, FINE_VELOCITY, sizeof(FINE_VELOCITY));
    memcpy(spin, FINE_SPIN, sizeof(FINE_SPIN));
    fine_rotation(largest, rotation);
    assert_fine(position, 3);
    assert_fine(rotation, 4);
    assert_fine(velocity, 3);
    assert_fine(spin, 3);
}

/* ---- the real seam's state records ---- */

static const sync_limits_t LIMITS = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};

enum { RECORDS_MAX = 160 };
static sync_record_t records[RECORDS_MAX];
static uint32_t record_count;

static void add(sync_record_t record) {
    TEST_ASSERT_TRUE(record_count < RECORDS_MAX);
    records[record_count++] = record;
}

static sync_record_t record_of(bool middle) {
    sync_record_t r = {.slot = (uint16_t)(middle ? 0x2A7 : BODY_SYNC_BODIES_MAX - 1), .generation_low = (uint8_t)(middle ? 0x6 : SYNC_GEN_MASK), .sim = true};
    memcpy(r.position, middle ? MIDDLE_POSITION : FULL_POSITION, sizeof(r.position));
    memcpy(r.rotation, middle ? MIDDLE_ROTATION : FULL_ROTATION, sizeof(r.rotation));
    memcpy(r.velocity, middle ? MIDDLE_VELOCITY : FULL_VELOCITY, sizeof(r.velocity));
    memcpy(r.angular, middle ? MIDDLE_SPIN : FULL_SPIN, sizeof(r.angular));
    return r;
}

static sync_rare_t rare_of(bool middle, uint8_t groups) {
    sync_rare_t rare = {.groups = groups,
                        .kinematic = true,
                        .base_kinematic = !middle,
                        .locks = (uint8_t)(middle ? 0x15 : LOCKS_ALL),
                        .flags = (uint8_t)(middle ? 0x6 : FLAGS_ALL),
                        .seat = (uint8_t)(middle ? 2 : BODY_SYNC_SEATS_MAX - 1),
                        .number = (uint16_t)(middle ? 0x1234 : UINT16_MAX),
                        .hold = middle ? BODY_SYNC_HOLD_UNTIL_SETTLED : BODY_SYNC_HOLD_UNTIL_REST,
                        .holder_slot = (uint16_t)(middle ? 0x123 : BODY_SYNC_BODIES_MAX - 1),
                        .holder_generation_low = (uint8_t)(middle ? 0x9 : SYNC_GEN_MASK),
                        .data_size = (uint8_t)(middle ? 5 : SYNC_DATA_MAX)};
    for (uint32_t i = 0; i < SYNC_DATA_MAX; i++) {
        rare.data[i] = (uint8_t)(middle ? 0x31U + 0x11U * i : 0xFFU);
    }
    return rare;
}

static void build_real_records(void) {
    record_count = 0;
    for (int middle = 0; middle < 2; middle++) {
        const sync_record_t base = record_of(middle);
        /* The head's four booleans each alone, and all off: sim, rest, rare, relayed. */
        add(base);
        sync_record_t copy = base;
        copy.sim = false;
        add(copy);
        sync_record_t stamped = base;
        stamped.at_rest = true;
        stamped.rest_stamped = true;
        stamped.rest_stamp = middle ? 0x00ABCDEFU : UINT32_MAX;
        add(stamped);
        sync_record_t copy_rare = copy;
        copy_rare.rare = rare_of(middle, SYNC_RARE_FLAGS);
        add(copy_rare);
        sync_record_t copy_relayed = copy;
        copy_relayed.origin = (sync_origin_t){.relayed = true, .seat = (uint8_t)(middle ? 1 : BODY_SYNC_SEATS_MAX - 1), .age = (uint8_t)(middle ? 37 : SYNC_RELAY_AGE_MAX)};
        add(copy_relayed);
        /* A rest record with no stamp, and relayed ones. */
        sync_record_t unstamped = base;
        unstamped.at_rest = true;
        add(unstamped);
        sync_record_t relayed = base;
        relayed.origin = copy_relayed.origin;
        add(relayed);
        sync_record_t relayed_rest = relayed;
        relayed_rest.at_rest = true;
        add(relayed_rest);
        /* Ownership stamps: the short form (0) every record above has, and the long form at its
           smallest and largest, on a sender's own record and a relayed one. */
        sync_record_t moved = copy;
        moved.origin.number = middle ? 1u : UINT16_MAX;
        add(moved);
        sync_record_t moved_relayed = relayed;
        moved_relayed.origin.number = middle ? 0x1234u : 0x8000u;
        add(moved_relayed);
        /* Each rare group alone, then all together, then a holder group naming none and an empty
           data group. */
        for (uint8_t group = 1; group <= SYNC_RARE_DATA; group = (uint8_t)(group << 1)) {
            sync_record_t one = base;
            one.rare = rare_of(middle, group);
            add(one);
        }
        sync_record_t every = base;
        every.rare = rare_of(middle, SYNC_RARE_ALL);
        add(every);
        sync_record_t no_holder = base;
        no_holder.rare = rare_of(middle, SYNC_RARE_HOLDER);
        no_holder.rare.holder_slot = BODY_SYNC_BODIES_MAX;
        add(no_holder);
        sync_record_t no_data = base;
        no_data.rare = rare_of(middle, SYNC_RARE_DATA);
        no_data.rare.data_size = 0;
        add(no_data);
    }
    /* Fine values, each rotation selector, sim and copy. */
    for (int largest = 0; largest < 4; largest++) {
        sync_record_t fine = record_of(true);
        fine_vectors(largest, fine.position, fine.rotation, fine.velocity, fine.angular);
        add(fine);
        fine.sim = false;
        add(fine);
    }
    /* The rare motion group's two booleans and six lock bits each alone, and all off; the flag
       bits each alone, and none; every hold. */
    const sync_record_t base = record_of(true);
    for (int bit = -1; bit < 8; bit++) {
        sync_record_t one = base;
        one.rare = rare_of(true, SYNC_RARE_MOTION);
        one.rare.kinematic = bit == 0;
        one.rare.base_kinematic = bit == 1;
        one.rare.locks = (uint8_t)(bit >= 2 ? 1U << (bit - 2) : 0U);
        add(one);
    }
    for (int bit = -1; bit < BODY_SYNC_FLAG_BITS; bit++) {
        sync_record_t one = base;
        one.rare = rare_of(true, SYNC_RARE_FLAGS);
        one.rare.flags = (uint8_t)(bit >= 0 ? 1U << bit : 0U);
        add(one);
    }
    for (int hold = BODY_SYNC_HOLD_UNTIL_RELEASE; hold <= BODY_SYNC_HOLD_UNTIL_REST; hold++) {
        sync_record_t one = base;
        one.rare = rare_of(true, SYNC_RARE_AUTHORITY);
        one.rare.hold = (uint8_t)hold;
        add(one);
    }
}

static void take_real(const sync_record_t *r) {
    take_u32((uint32_t)r->origin.relayed | (uint32_t)r->origin.seat << 8 | (uint32_t)r->origin.age << 16);
    take_u32(r->origin.number);
    take_u32((uint32_t)r->slot | (uint32_t)r->generation_low << 16);
    take_u32((uint32_t)r->sim | (uint32_t)r->at_rest << 1 | (uint32_t)r->rest_stamped << 2);
    take_u32(r->rest_stamp);
    take_floats(r->position, 3);
    take_floats(r->rotation, 4);
    take_floats(r->velocity, 3);
    take_floats(r->angular, 3);
    const sync_rare_t *a = &r->rare;
    take_u32((uint32_t)a->groups | (uint32_t)a->kinematic << 8 | (uint32_t)a->base_kinematic << 9 | (uint32_t)a->locks << 16 | (uint32_t)a->flags << 24);
    take_u32((uint32_t)a->seat | (uint32_t)a->number << 8 | (uint32_t)a->hold << 24);
    take_u32((uint32_t)a->holder_slot | (uint32_t)a->holder_generation_low << 16 | (uint32_t)a->data_size << 24);
    take(a->data, a->data_size);
}

/* One packet of `count` records from `first`, read back whole by the codec's own reader. */
static void put_packet(const sync_codec_t *codec, uint32_t first, uint32_t count) {
    uint8_t packet[1200];
    sync_packet_writer_t writer;
    sync_packet_begin(&writer, packet, sizeof(packet));
    for (uint32_t i = first; i < first + count; i++) {
        sync_record_t record = records[i];
        TEST_ASSERT_TRUE_MESSAGE(sync_codec_limit(codec, &record), "a canonical record is no longer legal");
        TEST_ASSERT_TRUE(sync_packet_add(&writer, codec, &record));
    }
    const uint32_t size = sync_packet_finish(&writer);
    TEST_ASSERT_TRUE(size > 0);
    take(packet, size);
    sync_record_t back[8];
    uint32_t read = 0;
    char why[128] = "";
    TEST_ASSERT_TRUE_MESSAGE(sync_packet_read(codec, BODY_SYNC_SEATS_MAX, packet, size, back, 8, &read, why, sizeof(why)), why);
    TEST_ASSERT_EQUAL_UINT32(count, read);
    for (uint32_t i = 0; i < read; i++) {
        take_real(&back[i]);
    }
}

/* Each record alone, then packets of three, where most records start and end mid-byte. */
static void test_the_real_state_layout_matches_its_protocol(void) {
    sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    build_real_records();
    digest = 0xCBF29CE484222325ULL;
    for (uint32_t i = 0; i < record_count; i++) {
        put_packet(&codec, i, 1);
    }
    for (uint32_t i = 0; i + 3 <= record_count; i += 3) {
        put_packet(&codec, i, 3);
    }
    check_digest("body_sync_state", "SYNC_PROTOCOL", SYNC_PROTOCOL);
}

/* ---- the stub's state packet ---- */

static const stub_limits_t STUB_LIMITS = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};

static stub_body_state_t body_of(bool middle) {
    stub_body_state_t b = {.id = middle ? body_sync_id_make(0x2A7, 0x1234) : body_sync_id_make(BODY_SYNC_BODIES_MAX - 1, UINT16_MAX),
                           .seat = (uint8_t)(middle ? 2 : BODY_SYNC_SEATS_MAX - 1),
                           .number = (uint16_t)(middle ? 0x0567 : UINT16_MAX),
                           .hold = (uint8_t)(middle ? 1 : STUB_HOLD_MAX),
                           .holder = middle ? body_sync_id_make(0x123, 0x0089) : body_sync_id_make(BODY_SYNC_BODIES_MAX - 2, UINT16_MAX),
                           .flags = (uint8_t)(middle ? 0x6 : FLAGS_ALL),
                           .kinematic = true,
                           .base_kinematic = !middle,
                           .asleep = !middle,
                           .locks = (uint8_t)(middle ? 0x15 : LOCKS_ALL),
                           .data_size = (uint8_t)(middle ? 5 : STUB_DATA_MAX)};
    for (uint32_t i = 0; i < b.data_size; i++) {
        b.data[i] = (uint8_t)(middle ? 0x31U + 0x11U * i : 0xFFU);
    }
    memcpy(b.position, middle ? MIDDLE_POSITION : FULL_POSITION, sizeof(b.position));
    memcpy(b.rotation, middle ? MIDDLE_ROTATION : FULL_ROTATION, sizeof(b.rotation));
    memcpy(b.velocity, middle ? MIDDLE_VELOCITY : FULL_VELOCITY, sizeof(b.velocity));
    memcpy(b.angular, middle ? MIDDLE_SPIN : FULL_SPIN, sizeof(b.angular));
    return b;
}

static void take_stub_body(const stub_body_state_t *b) {
    take_u32(b->id);
    take_u32((uint32_t)b->seat | (uint32_t)b->number << 8 | (uint32_t)b->hold << 24);
    take_u32(b->holder);
    take_u32((uint32_t)b->flags | (uint32_t)b->kinematic << 4 | (uint32_t)b->base_kinematic << 5 | (uint32_t)b->asleep << 6 | (uint32_t)b->locks << 8 |
             (uint32_t)b->data_size << 16);
    take(b->data, STUB_DATA_MAX);
    take_floats(b->position, 3);
    take_floats(b->rotation, 4);
    take_floats(b->velocity, 3);
    take_floats(b->angular, 3);
}

static void put_state(const stub_body_state_t *bodies, uint32_t count) {
    const uint32_t size = STUB_HEADER_BYTES + count * STUB_BODY_BYTES;
    uint8_t *packet = malloc(size);
    stub_body_state_t *back = malloc(sizeof(*back) * count);
    TEST_ASSERT_NOT_NULL(packet);
    TEST_ASSERT_NOT_NULL(back);
    stub_wire_put_header(packet, (uint16_t)count);
    for (uint32_t i = 0; i < count; i++) {
        stub_wire_put_body(packet + STUB_HEADER_BYTES + i * STUB_BODY_BYTES, &bodies[i]);
    }
    take(packet, size);
    uint32_t read = 0;
    char why[128] = "";
    TEST_ASSERT_TRUE_MESSAGE(stub_wire_read_state(packet, size, BODY_SYNC_SEATS_MAX, &STUB_LIMITS, back, STUB_SLOTS, &read, why, sizeof(why)), why);
    TEST_ASSERT_EQUAL_UINT32(count, read);
    for (uint32_t i = 0; i < read; i++) {
        take_stub_body(&back[i]);
    }
    free(back);
    free(packet);
}

/* Two bodies, full then middle, and one of fine values; one body per flag, lock and boolean bit, and one with none; and
   a packet of every slot, past what a one-byte count holds. */
static void test_the_stub_state_layout_matches_its_version(void) {
    digest = 0xCBF29CE484222325ULL;
    stub_body_state_t three[3] = {body_of(false), body_of(true), body_of(true)};
    three[2].id = body_sync_id_make(0x2A8, 0x1235);
    fine_vectors(1, three[2].position, three[2].rotation, three[2].velocity, three[2].angular);
    put_state(three, 3);

    enum { WALKED = BODY_SYNC_FLAG_BITS + 3 + 6 };
    stub_body_state_t walk[1 + WALKED];
    uint32_t n = 0;
    for (int bit = -1; bit < WALKED; bit++) {
        stub_body_state_t b = body_of(true);
        b.flags = (uint8_t)(bit >= 0 && bit < BODY_SYNC_FLAG_BITS ? 1U << bit : 0U);
        b.kinematic = bit == BODY_SYNC_FLAG_BITS;
        b.base_kinematic = bit == BODY_SYNC_FLAG_BITS + 1;
        b.asleep = bit == BODY_SYNC_FLAG_BITS + 2;
        b.locks = (uint8_t)(bit >= BODY_SYNC_FLAG_BITS + 3 ? 1U << (bit - BODY_SYNC_FLAG_BITS - 3) : 0U);
        b.id = body_sync_id_make((uint32_t)(bit + 1), 0x0042);
        walk[n++] = b;
    }
    put_state(walk, n);

    stub_body_state_t *every = malloc(sizeof(*every) * STUB_SLOTS);
    TEST_ASSERT_NOT_NULL(every);
    for (uint32_t slot = 0; slot < STUB_SLOTS; slot++) {
        every[slot] = body_of(slot % 2 == 1);
        every[slot].id = body_sync_id_make(slot, 1U + slot % 7U);
        every[slot].holder = 0;
    }
    put_state(every, STUB_SLOTS);
    free(every);
    check_digest("body_sync_stub", "STUB_WIRE_VERSION", STUB_WIRE_VERSION);
}

/* ---- the reliable records ---- */

static stub_record_t seam_record_of(stub_record_type_t type, bool middle) {
    stub_record_t r = {.type = type, .id = middle ? body_sync_id_make(0x2A7, 0x1234) : body_sync_id_make(BODY_SYNC_BODIES_MAX - 1, UINT16_MAX)};
    if (type == STUB_REC_CLAIM) {
        r.hold = (uint8_t)(middle ? 1 : STUB_HOLD_MAX);
        r.sequence = (uint16_t)(middle ? 0x0567 : UINT16_MAX);
    }
    if (type == STUB_REC_RELEASE || type == STUB_REC_ASSIGN || type == STUB_REC_REST) {
        r.number = (uint16_t)(middle ? 0x0789 : UINT16_MAX);
    }
    if (type == STUB_REC_RELEASE || type == STUB_REC_ASSIGN) {
        r.sequence = (uint16_t)(middle ? 0x0567 : UINT16_MAX);
        r.flags = (uint8_t)(middle ? 0x6 : FLAGS_ALL);
        r.motion_known = true;
        r.kinematic = !middle;
        r.base_kinematic = true;
        r.locks = (uint8_t)(middle ? 0x15 : LOCKS_ALL);
        r.data_size = (uint8_t)(middle ? 5 : STUB_DATA_MAX);
        for (uint32_t i = 0; i < r.data_size; i++) {
            r.data[i] = (uint8_t)(middle ? 0x31U + 0x11U * i : 0xFFU);
        }
    }
    if (type == STUB_REC_ASSIGN) {
        r.seat = (uint8_t)(middle ? 2 : BODY_SYNC_SEATS_MAX - 1);
        r.hold = (uint8_t)(middle ? 1 : STUB_HOLD_MAX);
        r.holder = middle ? body_sync_id_make(0x123, 0x0089) : body_sync_id_make(BODY_SYNC_BODIES_MAX - 2, UINT16_MAX);
        r.forced = 1;
    }
    if (type == STUB_REC_REST) {
        r.tick = middle ? 0x00ABCDEFU : UINT32_MAX;
    }
    return r;
}

static void put_seam_record(const stub_record_t *record) {
    uint8_t bytes[STUB_RECORD_BYTES_MAX];
    const uint32_t size = stub_wire_put_record(record, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE_MESSAGE(size > 0, "a canonical record is no longer legal");
    take(bytes, size);
    const bool from_host = record->type == STUB_REC_ASSIGN || record->type == STUB_REC_REST;
    stub_record_t r;
    char why[128] = "";
    TEST_ASSERT_TRUE_MESSAGE(stub_wire_read_record(bytes, size, BODY_SYNC_SEATS_MAX, from_host, &r, why, sizeof(why)), why);
    take_u32((uint32_t)r.type | (uint32_t)r.seat << 8 | (uint32_t)r.hold << 16 | (uint32_t)r.forced << 24);
    take_u32(r.id);
    take_u32((uint32_t)r.number | (uint32_t)r.sequence << 16);
    take_u32(r.holder);
    take_u32(r.tick);
    take_u32((uint32_t)r.flags | (uint32_t)r.motion_known << 4 | (uint32_t)r.kinematic << 5 | (uint32_t)r.base_kinematic << 6 | (uint32_t)r.locks << 8 |
             (uint32_t)r.data_size << 16);
    take(r.data, STUB_DATA_MAX);
}

/* Every type full and middle; then a release and an assignment per flag, lock and boolean bit,
   and with none. */
static void test_the_reliable_record_layout_matches_its_format(void) {
    digest = 0xCBF29CE484222325ULL;
    for (int type = STUB_REC_CLAIM; type <= STUB_REC_REST; type++) {
        for (int middle = 0; middle < 2; middle++) {
            const stub_record_t r = seam_record_of((stub_record_type_t)type, middle);
            put_seam_record(&r);
        }
    }
    enum { WALKED = BODY_SYNC_FLAG_BITS + 4 + 6 };
    const stub_record_type_t walked[2] = {STUB_REC_RELEASE, STUB_REC_ASSIGN};
    for (int t = 0; t < 2; t++) {
        for (int bit = -1; bit < WALKED; bit++) {
            stub_record_t r = seam_record_of(walked[t], true);
            r.flags = (uint8_t)(bit >= 0 && bit < BODY_SYNC_FLAG_BITS ? 1U << bit : 0U);
            r.motion_known = bit == BODY_SYNC_FLAG_BITS;
            r.kinematic = bit == BODY_SYNC_FLAG_BITS + 1;
            r.base_kinematic = bit == BODY_SYNC_FLAG_BITS + 2;
            r.forced = (uint8_t)(walked[t] == STUB_REC_ASSIGN && bit == BODY_SYNC_FLAG_BITS + 3);
            r.locks = (uint8_t)(bit >= BODY_SYNC_FLAG_BITS + 4 ? 1U << (bit - BODY_SYNC_FLAG_BITS - 4) : 0U);
            put_seam_record(&r);
        }
    }
    check_digest("body_sync_records", "STUB_RECORD_FORMAT", STUB_RECORD_FORMAT);
}

/* ---- the late joiner's table ---- */

enum { SPAWN_BASE = 512, TEMPLATES = 0xFF };

static body_sync_id_t scene_id(void *context, uint32_t slot) {
    (void)context;
    return body_sync_id_make(slot, 0x1234);
}

static const body_sync_table_limits_t TABLE_LIMITS = {.seats = BODY_SYNC_SEATS_MAX,
                                                      .bounds_min = {-40.0f, -15.0f, -40.0f},
                                                      .bounds_max = {40.0f, 50.0f, 40.0f},
                                                      .max_speed = 100.0f,
                                                      .max_spin = 200.0f,
                                                      .slots = BODY_SYNC_BODIES_MAX,
                                                      .spawn_base = SPAWN_BASE,
                                                      .template_count = TEMPLATES,
                                                      .scene_id = scene_id};

/* The full entry is a spawn in the last slot held by the middle one, a scene body. */
static body_sync_table_entry_t entry_of(bool middle) {
    body_sync_table_entry_t e = {.id = middle ? scene_id(NULL, 0x123) : body_sync_id_make(BODY_SYNC_BODIES_MAX - 1, UINT16_MAX),
                                 .seat = (uint8_t)(middle ? 2 : BODY_SYNC_SEATS_MAX - 1),
                                 .number = (uint16_t)(middle ? 0x0567 : UINT16_MAX),
                                 .hold = middle ? BODY_SYNC_HOLD_UNTIL_SETTLED : BODY_SYNC_HOLD_UNTIL_REST,
                                 .holder = middle ? BODY_SYNC_ID_NONE : scene_id(NULL, 0x123),
                                 .flags = (uint8_t)(middle ? 0x6 : FLAGS_ALL),
                                 .base_kinematic = !middle,
                                 .source = (uint8_t)(middle ? BODY_SYNC_TABLE_SCENE : TEMPLATES - 1)};
    memcpy(e.position, middle ? MIDDLE_POSITION : FULL_POSITION, sizeof(e.position));
    memcpy(e.rotation, middle ? MIDDLE_ROTATION : FULL_ROTATION, sizeof(e.rotation));
    memcpy(e.velocity, middle ? MIDDLE_VELOCITY : FULL_VELOCITY, sizeof(e.velocity));
    memcpy(e.angular, middle ? MIDDLE_SPIN : FULL_SPIN, sizeof(e.angular));
    return e;
}

static void put_table(const body_sync_table_entry_t *entries, uint32_t count) {
    const uint32_t capacity = BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES;
    uint8_t *table = malloc(capacity);
    TEST_ASSERT_NOT_NULL(table);
    const uint32_t size = body_sync_table_encode(entries, count, table, capacity);
    TEST_ASSERT_EQUAL_UINT32(capacity, size);
    take(table, size);
    uint32_t read = 0;
    char why[160] = "";
    TEST_ASSERT_TRUE_MESSAGE(body_sync_table_check(table, size, &TABLE_LIMITS, &read, why, sizeof(why)), why);
    TEST_ASSERT_EQUAL_UINT32(count, read);
    for (uint32_t i = 0; i < read; i++) {
        body_sync_table_entry_t e;
        body_sync_table_entry(table, i, &e);
        take_u32(e.id);
        take_u32((uint32_t)e.seat | (uint32_t)e.number << 8 | (uint32_t)e.hold << 24);
        take_u32(e.holder);
        take_u32((uint32_t)e.flags | (uint32_t)e.base_kinematic << 8 | (uint32_t)e.source << 16);
        take_floats(e.position, 3);
        take_floats(e.rotation, 4);
        take_floats(e.velocity, 3);
        take_floats(e.angular, 3);
    }
    free(table);
}

/* Two entries, full and middle, and one of fine values; one per flag bit and the base type, and one with none; and every
   slot of a world, past what a one-byte count holds. */
static void test_the_join_table_layout_matches_its_version(void) {
    digest = 0xCBF29CE484222325ULL;
    body_sync_table_entry_t three[3] = {entry_of(false), entry_of(true), entry_of(true)};
    three[2].id = scene_id(NULL, 0x124);
    fine_vectors(2, three[2].position, three[2].rotation, three[2].velocity, three[2].angular);
    put_table(three, 3);

    body_sync_table_entry_t walk[2 + BODY_SYNC_FLAG_BITS];
    uint32_t n = 0;
    for (int bit = -1; bit <= BODY_SYNC_FLAG_BITS; bit++) {
        body_sync_table_entry_t e = entry_of(true);
        e.id = scene_id(NULL, (uint32_t)(bit + 1));
        e.flags = (uint8_t)(bit >= 0 && bit < BODY_SYNC_FLAG_BITS ? 1U << bit : 0U);
        e.base_kinematic = bit == BODY_SYNC_FLAG_BITS;
        walk[n++] = e;
    }
    put_table(walk, n);

    body_sync_table_entry_t *every = malloc(sizeof(*every) * BODY_SYNC_BODIES_MAX);
    TEST_ASSERT_NOT_NULL(every);
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        every[slot] = entry_of(slot % 2 == 1);
        every[slot].holder = BODY_SYNC_ID_NONE;
        if (slot < SPAWN_BASE) {
            every[slot].id = scene_id(NULL, slot);
            every[slot].source = BODY_SYNC_TABLE_SCENE;
        } else {
            every[slot].id = body_sync_id_make(slot, 1U + slot % 5U);
            every[slot].source = (uint8_t)(slot % TEMPLATES);
        }
    }
    put_table(every, BODY_SYNC_BODIES_MAX);
    free(every);
    check_digest("body_sync_table", "BODY_SYNC_TABLE_VERSION", BODY_SYNC_TABLE_VERSION);
}

/* ---- the key a game folds into coop's build_key ---- */

static void test_the_wire_key_moves_with_every_layout_version(void) {
    const uint32_t versions[4] = {SYNC_PROTOCOL, STUB_WIRE_VERSION, STUB_RECORD_FORMAT, BODY_SYNC_TABLE_VERSION};
    const uint64_t key = sync_wire_key_of(versions[0], versions[1], versions[2], versions[3]);
    TEST_ASSERT_TRUE(key == body_sync_wire_key());
    for (int i = 0; i < 4; i++) {
        uint32_t moved[4];
        memcpy(moved, versions, sizeof(moved));
        moved[i]++;
        TEST_ASSERT_TRUE_MESSAGE(sync_wire_key_of(moved[0], moved[1], moved[2], moved[3]) != key, "a layout version that leaves the wire key alone");
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_real_state_layout_matches_its_protocol);
    RUN_TEST(test_the_stub_state_layout_matches_its_version);
    RUN_TEST(test_the_reliable_record_layout_matches_its_format);
    RUN_TEST(test_the_join_table_layout_matches_its_version);
    RUN_TEST(test_the_wire_key_moves_with_every_layout_version);
    return UNITY_END();
}
