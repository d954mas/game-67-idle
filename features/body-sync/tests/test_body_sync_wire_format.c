/* The seam's byte layouts, watched: the real seam's state records, the stub's state and reliable
   records (the real seam sends the same records), and a late joiner's table. Each is encoded with
   every field at its legal maximum and again with distinct middle values, so a field's width and
   its place both show in the digest. Each digest is a golden keyed by its format's version, so a
   layout change under the same version fails here. */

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
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

#define RERECORD "GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R wire_format"

static uint64_t digest;

/* FNV-1a 64 over each sample's length, then its bytes, so where one sample ends counts too. */
static void take(const uint8_t *bytes, uint32_t size) {
    uint8_t length[4] = {(uint8_t)size, (uint8_t)(size >> 8), (uint8_t)(size >> 16), (uint8_t)(size >> 24)};
    for (int part = 0; part < 2; part++) {
        const uint8_t *at = part == 0 ? length : bytes;
        const uint32_t count = part == 0 ? 4U : size;
        for (uint32_t i = 0; i < count; i++) {
            digest = (digest ^ at[i]) * 0x100000001B3ULL;
        }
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

static const sync_limits_t LIMITS = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};

static sync_rare_t rare_full(uint8_t groups) {
    sync_rare_t rare = {.groups = groups,
                        .kinematic = true,
                        .base_kinematic = true,
                        .locks = 0x3F,
                        .flags = (1U << BODY_SYNC_FLAG_BITS) - 1U,
                        .seat = BODY_SYNC_SEATS_MAX - 1,
                        .number = UINT16_MAX,
                        .hold = BODY_SYNC_HOLD_UNTIL_REST,
                        .holder_slot = BODY_SYNC_BODIES_MAX - 1,
                        .holder_generation_low = SYNC_GEN_MASK,
                        .data_size = SYNC_DATA_MAX};
    memset(rare.data, 0xFF, sizeof(rare.data));
    return rare;
}

static sync_rare_t rare_middle(uint8_t groups) {
    sync_rare_t rare = {.groups = groups,
                        .kinematic = true,
                        .base_kinematic = false,
                        .locks = 0x15,
                        .flags = 0x6,
                        .seat = 2,
                        .number = 0x1234,
                        .hold = BODY_SYNC_HOLD_UNTIL_SETTLED,
                        .holder_slot = 0x123,
                        .holder_generation_low = 0x9,
                        .data_size = 5,
                        .data = {0x31, 0x42, 0x53, 0x64, 0x75}};
    return rare;
}

/* At its legal maximum: the last slot and generation, the box's high corner, a motion along each
   axis at its limit. */
static sync_record_t record_full(void) {
    return (sync_record_t){.slot = BODY_SYNC_BODIES_MAX - 1,
                           .generation_low = SYNC_GEN_MASK,
                           .sim = true,
                           .position = {40.0f, 50.0f, 40.0f},
                           .rotation = {0.5f, 0.5f, 0.5f, 0.5f},
                           .velocity = {100.0f, 0.0f, 0.0f},
                           .angular = {0.0f, 200.0f, 0.0f}};
}

static sync_record_t record_middle(void) {
    return (sync_record_t){.slot = 0x2A7,
                           .generation_low = 0x6,
                           .sim = true,
                           .position = {12.5f, -3.25f, 27.75f},
                           .rotation = {0.1825742f, 0.3651484f, 0.5477226f, 0.7302967f},
                           .velocity = {7.5f, -2.25f, 11.0f},
                           .angular = {-4.0f, 9.5f, 1.75f}};
}

static void put_record(const sync_codec_t *codec, sync_record_t record) {
    TEST_ASSERT_TRUE_MESSAGE(sync_codec_limit(codec, &record), "a canonical record is no longer legal");
    uint8_t packet[256];
    sync_packet_writer_t writer;
    sync_packet_begin(&writer, packet, sizeof(packet));
    TEST_ASSERT_TRUE(sync_packet_add(&writer, codec, &record));
    const uint32_t size = sync_packet_finish(&writer);
    TEST_ASSERT_TRUE(size > 0);
    take(packet, size);
}

/* Each record shape twice, full and middle: sim in motion, copy, at rest with its stamp,
   relayed, each rare group alone, and all of them together. */
static void test_the_real_state_layout_matches_its_version(void) {
    sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    digest = 0xCBF29CE484222325ULL;
    for (int middle = 0; middle < 2; middle++) {
        const sync_record_t base = middle ? record_middle() : record_full();
        put_record(&codec, base);

        sync_record_t copy = base;
        copy.sim = false;
        put_record(&codec, copy);

        sync_record_t rest = base;
        rest.at_rest = true;
        rest.rest_stamped = true;
        rest.rest_stamp = middle ? 0x00ABCDEFU : UINT32_MAX;
        put_record(&codec, rest);

        sync_record_t relayed = base;
        relayed.origin = (sync_origin_t){.relayed = true, .seat = (uint8_t)(middle ? 1 : BODY_SYNC_SEATS_MAX - 1), .age = (uint8_t)(middle ? 37 : SYNC_RELAY_AGE_MAX)};
        put_record(&codec, relayed);

        for (uint8_t group = 1; group <= SYNC_RARE_DATA; group = (uint8_t)(group << 1)) {
            sync_record_t one = base;
            one.rare = middle ? rare_middle(group) : rare_full(group);
            put_record(&codec, one);
        }
        sync_record_t every = base;
        every.rare = middle ? rare_middle(SYNC_RARE_ALL) : rare_full(SYNC_RARE_ALL);
        put_record(&codec, every);
    }
    check_digest("body_sync_state", "BODY_SYNC_WIRE_VERSION", BODY_SYNC_WIRE_VERSION);
}

static stub_body_state_t body_full(void) {
    stub_body_state_t body = {.id = UINT32_MAX,
                              .seat = BODY_SYNC_SEATS_MAX - 1,
                              .number = UINT16_MAX,
                              .hold = STUB_HOLD_MAX,
                              .holder = UINT32_MAX,
                              .flags = (1U << BODY_SYNC_FLAG_BITS) - 1U,
                              .kinematic = true,
                              .base_kinematic = true,
                              .asleep = true,
                              .locks = STUB_LOCKS_ALL,
                              .data_size = STUB_DATA_MAX,
                              .position = {40.0f, 50.0f, 40.0f},
                              .rotation = {0.5f, 0.5f, 0.5f, 0.5f},
                              .velocity = {100.0f, 0.0f, 0.0f},
                              .angular = {0.0f, 200.0f, 0.0f}};
    memset(body.data, 0xFF, sizeof(body.data));
    return body;
}

static stub_body_state_t body_middle(void) {
    return (stub_body_state_t){.id = 0x00C0FFEE,
                               .seat = 2,
                               .number = 0x1234,
                               .hold = 1,
                               .holder = 0x00BEEF07,
                               .flags = 0x6,
                               .kinematic = true,
                               .base_kinematic = false,
                               .asleep = true,
                               .locks = 0x15,
                               .data_size = 5,
                               .data = {0x31, 0x42, 0x53, 0x64, 0x75},
                               .position = {12.5f, -3.25f, 27.75f},
                               .rotation = {0.1825742f, 0.3651484f, 0.5477226f, 0.7302967f},
                               .velocity = {7.5f, -2.25f, 11.0f},
                               .angular = {-4.0f, 9.5f, 1.75f}};
}

static stub_record_t stub_record_full(stub_record_type_t type) {
    stub_record_t record = {.type = type,
                            .id = UINT32_MAX,
                            .seat = BODY_SYNC_SEATS_MAX - 1,
                            .number = UINT16_MAX,
                            .hold = STUB_HOLD_MAX,
                            .sequence = UINT16_MAX,
                            .holder = UINT32_MAX,
                            .forced = 1,
                            .tick = UINT32_MAX,
                            .flags = (1U << BODY_SYNC_FLAG_BITS) - 1U,
                            .motion_known = true,
                            .kinematic = true,
                            .base_kinematic = true,
                            .locks = STUB_LOCKS_ALL,
                            .data_size = STUB_DATA_MAX};
    memset(record.data, 0xFF, sizeof(record.data));
    return record;
}

static stub_record_t stub_record_middle(stub_record_type_t type) {
    return (stub_record_t){.type = type,
                           .id = 0x00C0FFEE,
                           .seat = 2,
                           .number = 0x1234,
                           .hold = 1,
                           .sequence = 0x0567,
                           .holder = 0x00BEEF07,
                           .forced = 1,
                           .tick = 0x00ABCDEF,
                           .flags = 0x6,
                           .motion_known = true,
                           .kinematic = true,
                           .base_kinematic = false,
                           .locks = 0x15,
                           .data_size = 5,
                           .data = {0x31, 0x42, 0x53, 0x64, 0x75}};
}

/* A state packet of two bodies, full then middle, and every record type twice. */
static void test_the_stub_layout_matches_its_version(void) {
    digest = 0xCBF29CE484222325ULL;
    static uint8_t packet[STUB_HEADER_BYTES + 2 * STUB_BODY_BYTES];
    stub_wire_put_header(packet, 2);
    const stub_body_state_t full = body_full(), middle = body_middle();
    stub_wire_put_body(packet + STUB_HEADER_BYTES, &full);
    stub_wire_put_body(packet + STUB_HEADER_BYTES + STUB_BODY_BYTES, &middle);
    take(packet, sizeof(packet));
    for (int type = STUB_REC_CLAIM; type <= STUB_REC_REST; type++) {
        for (int mid = 0; mid < 2; mid++) {
            const stub_record_t record = mid ? stub_record_middle((stub_record_type_t)type) : stub_record_full((stub_record_type_t)type);
            uint8_t bytes[STUB_RECORD_BYTES_MAX];
            const uint32_t size = stub_wire_put_record(&record, bytes, sizeof(bytes));
            TEST_ASSERT_TRUE_MESSAGE(size > 0, "a canonical record is no longer legal");
            take(bytes, size);
        }
    }
    check_digest("body_sync_stub", "STUB_WIRE_VERSION", STUB_WIRE_VERSION);
}

/* Two entries, full then middle. */
static void test_the_join_table_layout_matches_its_version(void) {
    digest = 0xCBF29CE484222325ULL;
    const body_sync_table_entry_t entries[2] = {
        {.id = UINT32_MAX,
         .seat = BODY_SYNC_SEATS_MAX - 1,
         .number = UINT16_MAX,
         .hold = BODY_SYNC_HOLD_UNTIL_REST,
         .holder = UINT32_MAX,
         .flags = (1U << BODY_SYNC_FLAG_BITS) - 1U,
         .base_kinematic = true,
         .source = BODY_SYNC_TABLE_SCENE,
         .position = {40.0f, 50.0f, 40.0f},
         .rotation = {0.5f, 0.5f, 0.5f, 0.5f},
         .velocity = {100.0f, 0.0f, 0.0f},
         .angular = {0.0f, 200.0f, 0.0f}},
        {.id = 0x00C0FFEE,
         .seat = 2,
         .number = 0x1234,
         .hold = BODY_SYNC_HOLD_UNTIL_SETTLED,
         .holder = 0x00BEEF07,
         .flags = 0x6,
         .base_kinematic = true,
         .source = 0x17,
         .position = {12.5f, -3.25f, 27.75f},
         .rotation = {0.1825742f, 0.3651484f, 0.5477226f, 0.7302967f},
         .velocity = {7.5f, -2.25f, 11.0f},
         .angular = {-4.0f, 9.5f, 1.75f}},
    };
    uint8_t table[BODY_SYNC_TABLE_HEADER_BYTES + 2 * BODY_SYNC_TABLE_ENTRY_BYTES];
    const uint32_t size = body_sync_table_encode(entries, 2, table, sizeof(table));
    TEST_ASSERT_EQUAL_UINT32(sizeof(table), size);
    take(table, size);
    check_digest("body_sync_table", "BODY_SYNC_TABLE_VERSION", BODY_SYNC_TABLE_VERSION);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_real_state_layout_matches_its_version);
    RUN_TEST(test_the_stub_layout_matches_its_version);
    RUN_TEST(test_the_join_table_layout_matches_its_version);
    return UNITY_END();
}
