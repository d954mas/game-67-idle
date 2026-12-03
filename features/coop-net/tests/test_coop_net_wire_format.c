/* The session's wire layout, watched: every kind encoded with every field at its legal maximum
   and again with distinct middle values, so a field's width and its place both show. Every
   packet is read back by the session's own parser, and the digest covers the bytes and then the
   fields read, so a change on either side shows. The digest is a golden keyed by
   COOP_SESSION_PROTOCOL, so a layout change under the same protocol fails here. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_wire.h"
#include "features/coop_net/coop_session.h"
#include "features/test_goldens/test_goldens.h"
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

static uint8_t full[COOP_RELIABLE_CAP];
static uint8_t middle[16];
static uint8_t out[COOP_RELIABLE_CAP + 64];

static void take_u64(uint64_t value) {
    uint8_t bytes[8];
    for (int i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
    take(bytes, 8);
}

static void put(const coop_wire_msg_t *msg) {
    const uint32_t size = coop_wire_write(msg, out, sizeof(out));
    TEST_ASSERT_TRUE_MESSAGE(size > 0, "a canonical sample is no longer legal");
    take(out, size);
    uint8_t lane = 0;
    bool reliable = false;
    TEST_ASSERT_TRUE(coop_wire_route(msg->kind, &lane, &reliable));
    const bool from_host = msg->kind != COOP_WIRE_HELLO;
    coop_wire_msg_t back;
    TEST_ASSERT_TRUE_MESSAGE(coop_wire_parse(out, size, lane, reliable, from_host, &back), "the parser refused a canonical sample");
    take_u64((uint64_t)back.kind | (uint64_t)back.protocol << 8 | (uint64_t)back.seat << 32 | (uint64_t)back.seats << 40 | (uint64_t)back.has_ack << 48);
    take_u64(back.build_key);
    take_u64(back.player_key);
    take_u64(back.identity);
    take_u64((uint64_t)back.baseline_max | (uint64_t)back.tick_hz << 32);
    take_u64((uint64_t)back.tick | (uint64_t)back.reason << 32);
    take_u64((uint64_t)back.total | (uint64_t)back.number << 32);
    take_u64((uint64_t)back.ack | (uint64_t)back.ack_mask << 32);
    take_u64((uint64_t)back.ack_wait | (uint64_t)back.size << 16);
    if (back.size > 0) {
        take(back.bytes, back.size);
    }
}

static void test_the_session_wire_layout_matches_its_protocol(void) {
    memset(full, 0xFF, sizeof(full));
    for (uint32_t i = 0; i < sizeof(middle); i++) {
        middle[i] = (uint8_t)(0x21U + 7U * i);
    }
    digest = 0xCBF29CE484222325ULL;
    const uint32_t state_payload_max = 1200U - COOP_WIRE_STATE_BYTES;

    /* Another protocol is read as far as its number, which the session refuses with VERSION. */
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_HELLO, .protocol = 0xFFFF, .build_key = UINT64_MAX});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_HELLO, .protocol = COOP_SESSION_PROTOCOL, .build_key = UINT64_MAX, .player_key = UINT64_MAX, .baseline_max = UINT32_MAX,
                           .bytes = full, .size = COOP_WORLD_KEY_MAX});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_HELLO, .protocol = COOP_SESSION_PROTOCOL, .build_key = 0x1122334455667788ULL, .player_key = 0x0A0B0C0D0E0F1213ULL,
                           .baseline_max = 0x00ABCDEF, .bytes = middle, .size = 5});

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_WELCOME, .seat = COOP_SEATS_MAX - 1, .seats = COOP_SEATS_MAX, .tick = UINT32_MAX, .tick_hz = COOP_WIRE_TICK_HZ_MAX,
                           .bytes = full, .size = COOP_WORLD_KEY_MAX});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_WELCOME, .seat = 3, .seats = 6, .tick = 0x00C0FFEE, .tick_hz = 60, .bytes = middle, .size = 7});

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_JOINED, .seat = COOP_SEATS_MAX - 1, .identity = UINT64_MAX});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_JOINED, .seat = 5, .identity = 0x0123456789ABCDEFULL});

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_LEFT, .seat = COOP_SEATS_MAX - 1, .reason = UINT32_MAX});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_LEFT, .seat = 2, .reason = 0x00BEEF01});

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_RECORD, .tick = UINT32_MAX, .bytes = full, .size = COOP_RELIABLE_CAP - COOP_WIRE_RECORD_BYTES});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_RECORD, .tick = 0x0BADF00D, .bytes = middle, .size = 9});

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_STATE, .number = UINT32_MAX, .tick = UINT32_MAX, .has_ack = true, .ack = UINT32_MAX, .ack_mask = UINT32_MAX,
                           .ack_wait = UINT16_MAX, .bytes = full, .size = state_payload_max});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_STATE, .number = 0x00000101, .tick = 0x00020202, .has_ack = true, .ack = 0x00000F0E, .ack_mask = 0x5A5A0001,
                           .ack_wait = 0x0333, .bytes = middle, .size = 3});
    /* The heartbeat: no payload, no acknowledgement yet. */
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_STATE, .number = 0x00000707, .tick = 0x00000909});
    /* The acknowledgement mask's bits each alone, and none. */
    for (int bit = -1; bit < 32; bit++) {
        put(&(coop_wire_msg_t){.kind = COOP_WIRE_STATE, .number = 0x00000A0A, .tick = 0x00000B0B, .has_ack = true, .ack = 0x00000C0C,
                               .ack_mask = bit >= 0 ? 1U << bit : 0U, .ack_wait = 0x0D0D});
    }

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_BASELINE_FIRST, .total = UINT32_MAX, .tick = UINT32_MAX, .bytes = full,
                           .size = COOP_RELIABLE_CAP - COOP_WIRE_BASELINE_FIRST_BYTES});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_BASELINE_FIRST, .total = 0x00012345, .tick = 0x00054321, .bytes = middle, .size = 11});

    put(&(coop_wire_msg_t){.kind = COOP_WIRE_BASELINE_PIECE, .bytes = full, .size = COOP_RELIABLE_CAP - COOP_WIRE_BASELINE_PIECE_BYTES});
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_BASELINE_PIECE, .bytes = middle, .size = 13});

    /* CUT carries the kind alone. */
    put(&(coop_wire_msg_t){.kind = COOP_WIRE_CUT});

    check_digest("coop_session", "COOP_SESSION_PROTOCOL", COOP_SESSION_PROTOCOL);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_session_wire_layout_matches_its_protocol);
    return UNITY_END();
}
