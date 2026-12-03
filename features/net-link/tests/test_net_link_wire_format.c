/* The capture file's layout, watched: a file with payloads and one without, each holding a record
   with every field at its legal maximum and one with distinct middle values, so a field's width
   and its place both show in the digest. The digest is a golden keyed by
   NET_LINK_CAPTURE_VERSION, so a layout change under the same version fails here. */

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

/* The middle record first: a capture's clock never steps back, and the full one ends it. */
static void write_capture(const char *path, uint32_t flags) {
    net_link_capture_t *capture = net_link_capture_open(path, flags);
    TEST_ASSERT_NOT_NULL(capture);
    static const uint8_t middle[5] = {0x31, 0x42, 0x53, 0x64, 0x75};
    uint8_t full[16];
    memset(full, 0xFF, sizeof(full));
    net_link_capture_set_time(capture, 1234.567891);
    net_link_capture_record(capture, 0x2A, NET_LINK_CAPTURE_IN, 0x0123456789ABCDEFULL, 3, true, middle, sizeof(middle));
    net_link_capture_set_time(capture, 2.0e13); /* past the largest count of microseconds */
    net_link_capture_record(capture, UINT8_MAX, NET_LINK_CAPTURE_IN, UINT64_MAX, NET_LINK_LANES_MAX - 1, true, full, sizeof(full));
    TEST_ASSERT_TRUE(net_link_capture_ok(capture));
    net_link_capture_close(capture);

    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    static uint8_t bytes[256];
    const size_t size = fread(bytes, 1, sizeof(bytes), file);
    fclose(file);
    remove(path);
    TEST_ASSERT_TRUE(size > 0 && size < sizeof(bytes));
    take(bytes, (uint32_t)size);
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
