/* The capture file's layout, watched: a file with payloads and one without, each holding records
   with every field at its legal maximum and with distinct middle values, so a field's width and
   its place both show. Each file is read back by the capture's own reader, and the digest covers
   the bytes and then the fields read, so a change on either side shows. The digest is a golden
   keyed by NET_LINK_CAPTURE_VERSION, so a layout change under the same version fails here. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/net_link/net_link_capture.h"
#include "features/test_goldens/test_goldens.h"
#include "net_link_capture_internal.h"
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

static void take_u64(uint64_t value) {
    uint8_t bytes[8];
    for (int i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
    take(bytes, 8);
}

typedef struct sample {
    double time_s;
    uint8_t tag;
    net_link_capture_direction_t direction;
    uint64_t identity;
    uint8_t lane;
    bool reliable;
    uint32_t size;
} sample_t;

/* Every pair of direction and reliability, distinct tags and lanes, a size past 16 bits, and last
   every field at its largest: the latest time a count of microseconds holds and the reader's
   largest record. */
static const sample_t SAMPLES[] = {
    {1.5, 0x2A, NET_LINK_CAPTURE_OUT, 0x0123456789ABCDEFULL, 3, false, 5},
    {2.25, 0x3B, NET_LINK_CAPTURE_OUT, 0x1122334455667788ULL, 1, true, 16},
    {3.125, 0x4C, NET_LINK_CAPTURE_IN, 0x0A0B0C0D0E0F1213ULL, 2, false, 65536},
    {4.0, 0x5D, NET_LINK_CAPTURE_IN, 0x00C0FFEE00BEEF01ULL, 5, true, 7},
    {2.0e13, UINT8_MAX, NET_LINK_CAPTURE_IN, UINT64_MAX, NET_LINK_LANES_MAX - 1, true, 1U << 24},
};
enum { SAMPLE_COUNT = sizeof(SAMPLES) / sizeof(SAMPLES[0]) };

static void write_capture(const char *path, uint32_t flags) {
    uint8_t *payload = malloc(1U << 24);
    TEST_ASSERT_NOT_NULL(payload);
    for (uint32_t i = 0; i < 1U << 24; i++) {
        payload[i] = (uint8_t)(7U + 31U * i);
    }
    net_link_capture_t *capture = net_link_capture_open(path, flags);
    TEST_ASSERT_NOT_NULL(capture);
    for (int i = 0; i < SAMPLE_COUNT; i++) {
        const sample_t *s = &SAMPLES[i];
        net_link_capture_set_time(capture, s->time_s);
        net_link_capture_record(capture, s->tag, s->direction, s->identity, s->lane, s->reliable, payload, s->size);
    }
    TEST_ASSERT_TRUE(net_link_capture_ok(capture));
    net_link_capture_close(capture);
    free(payload);

    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    static uint8_t chunk[1 << 16];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        take(chunk, (uint32_t)got);
    }
    fclose(file);

    net_link_capture_reader_t *reader = net_link_capture_reader_open(path);
    TEST_ASSERT_NOT_NULL_MESSAGE(reader, "the reader refused a canonical capture");
    net_link_capture_record_t record;
    int read = 0;
    while (net_link_capture_reader_next(reader, &record)) {
        uint64_t time_bits;
        memcpy(&time_bits, &record.time_s, sizeof(time_bits));
        take_u64(time_bits);
        take_u64(record.identity);
        take_u64((uint64_t)record.size | (uint64_t)record.tag << 32 | (uint64_t)record.direction << 40 | (uint64_t)record.lane << 48 | (uint64_t)record.reliable << 56);
        if (record.payload) {
            take(record.payload, record.size);
        }
        read++;
    }
    TEST_ASSERT_FALSE_MESSAGE(net_link_capture_reader_failed(reader), "the reader refused a canonical record");
    net_link_capture_reader_close(reader);
    remove(path);
    TEST_ASSERT_EQUAL_INT(SAMPLE_COUNT, read);
}

static void test_the_capture_layout_matches_its_version(void) {
    digest = 0xCBF29CE484222325ULL;
    write_capture("net_link_wire_format_payload.nlcp", NET_LINK_CAPTURE_PAYLOAD);
    write_capture("net_link_wire_format_sizes.nlcp", 0);
    check_digest("net_link_capture", "NET_LINK_CAPTURE_VERSION", NET_LINK_CAPTURE_VERSION);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_capture_layout_matches_its_version);
    return UNITY_END();
}
