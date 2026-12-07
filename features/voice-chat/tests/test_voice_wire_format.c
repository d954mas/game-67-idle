/* The voice packet layout, watched: headers with every field at its legal maximum and again with
   distinct middle values, each read back by the session's own parser; the digest covers the
   bytes and then the fields read. It is a golden keyed by VOICE_WIRE_VERSION, so a layout change
   under the same version fails here. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/test_goldens/test_goldens.h"
#include "unity.h"
#include "voice_wire.h"

void setUp(void) {}
void tearDown(void) {}

#define RERECORD "GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R voice_wire_format"

static uint64_t digest;

/* FNV-1a 64 over each sample's length, then its bytes, so where one sample ends counts too. */
static void take(const uint8_t *bytes, uint32_t size) {
    const uint8_t length[4] = {(uint8_t)size, (uint8_t)(size >> 8), (uint8_t)(size >> 16), (uint8_t)(size >> 24)};
    for (uint32_t i = 0; i < 4u; i++) digest = (digest ^ length[i]) * 0x100000001B3ULL;
    for (uint32_t i = 0; i < size; i++) digest = (digest ^ bytes[i]) * 0x100000001B3ULL;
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
    if (!file) return false;
    char line[512];
    const size_t length = strlen(key);
    bool found = false;
    while (!found && fgets(line, sizeof(line), file)) found = strncmp(line, key, length) == 0 && (line[length] == ' ' || line[length] == '=');
    fclose(file);
    return found;
}

static void take_packet(uint8_t slot, uint8_t codec, uint16_t sequence, uint32_t payload) {
    static uint8_t packet[VOICE_WIRE_PACKET_MAX];
    memset(packet, 0xA5, sizeof(packet));
    voice_wire_write_header(packet, slot, codec, sequence);
    take(packet, VOICE_WIRE_HEADER);
    voice_wire_packet_t read;
    TEST_ASSERT_TRUE(voice_wire_parse(packet, VOICE_WIRE_HEADER + payload, &read));
    const uint8_t fields[7] = {read.slot, read.codec, (uint8_t)read.sequence, (uint8_t)(read.sequence >> 8), (uint8_t)read.payload_size,
                               (uint8_t)(read.payload_size >> 8), (uint8_t)(read.payload - packet)};
    take(fields, sizeof(fields));
}

void test_the_voice_packet_layout_is_watched(void) {
    digest = 0xCBF29CE484222325ULL;
    take_packet(31, 63, 0xFFFFu, VOICE_WIRE_PAYLOAD_MAX);
    take_packet(5, 9, 0x1234u, 1);
    take_packet(0, 1, 0, 960);
    char key[64], message[256];
    snprintf(key, sizeof(key), "voice_wire_v%u", (unsigned)VOICE_WIRE_VERSION);
    if (!recording() && !bank_has("wire_format", key)) {
        snprintf(message, sizeof(message), "no layout recorded for %s: record it with: %s", key, RERECORD);
        TEST_FAIL_MESSAGE(message);
    }
    if (test_golden_u64("wire_format", key, digest) != digest) {
        snprintf(message, sizeof(message), "the voice layout changed under VOICE_WIRE_VERSION = %u: bump it, then re-record with: %s", (unsigned)VOICE_WIRE_VERSION, RERECORD);
        TEST_FAIL_MESSAGE(message);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_voice_packet_layout_is_watched);
    return UNITY_END();
}
