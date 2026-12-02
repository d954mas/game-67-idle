/* The session's packets (coop_wire_parse). Input: one byte (bits 0-1: the lane, bit 2:
   reliable, bit 3: from the host), then the packet. An accepted packet came on its kind's lane
   and reliability and in a direction its kind may go. The wire has one spelling per message (zero
   padding, no trailing bytes), so an accepted packet written again is the same bytes; a hello
   of another protocol is the one exception, read no further than its protocol number. */

#include "coop_wire.h"
#include "features/coop_net/coop_session.h"
#include "fuzz_common.h"

static uint8_t written[COOP_WIRE_HELLO_BYTES + COOP_WORLD_KEY_MAX + 65536];

static void write_seeds(void) {
    static const uint8_t key[] = {'w', 'o', 'r', 'l', 'd', 0, 7};
    static const uint8_t payload[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    coop_wire_msg_t msgs[] = {
        {.kind = COOP_WIRE_HELLO, .protocol = COOP_SESSION_PROTOCOL, .build_key = 5, .player_key = 77, .baseline_max = 4096, .bytes = key, .size = sizeof(key)},
        {.kind = COOP_WIRE_HELLO, .protocol = COOP_SESSION_PROTOCOL, .build_key = 5, .player_key = 1},
        {.kind = COOP_WIRE_WELCOME, .seat = 2, .seats = 4, .tick_hz = 60, .tick = 1234, .bytes = key, .size = sizeof(key)},
        {.kind = COOP_WIRE_JOINED, .seat = 3, .identity = 0x1122334455667788ull},
        {.kind = COOP_WIRE_LEFT, .seat = 1, .reason = 2},
        {.kind = COOP_WIRE_RECORD, .tick = 99, .bytes = payload, .size = sizeof(payload)},
        {.kind = COOP_WIRE_STATE, .number = 7, .tick = 100, .has_ack = true, .ack = 5, .ack_mask = 0x0000FFF0u, .ack_wait = 40, .reads = 9, .bytes = payload, .size = 4},
        {.kind = COOP_WIRE_STATE, .number = 1, .tick = 3},
        {.kind = COOP_WIRE_BASELINE_FIRST, .tick = 50, .total = 20, .bytes = payload, .size = sizeof(payload)},
        {.kind = COOP_WIRE_CUT},
        {.kind = COOP_WIRE_BASELINE_PIECE, .bytes = payload, .size = 5},
    };
    for (uint32_t i = 0; i < sizeof(msgs) / sizeof(msgs[0]); i++) {
        uint8_t lane = 0;
        bool reliable = false;
        FUZZ_CHECK(coop_wire_route(msgs[i].kind, &lane, &reliable));
        bool from_host = msgs[i].kind != COOP_WIRE_HELLO && msgs[i].kind != COOP_WIRE_RECORD && msgs[i].kind != COOP_WIRE_STATE ? true : (i % 2) == 0;
        uint32_t size = coop_wire_write(&msgs[i], written + 1, sizeof(written) - 1);
        FUZZ_CHECK(size > 0);
        written[0] = (uint8_t)(lane | (reliable ? 4u : 0u) | (from_host ? 8u : 0u));
        fuzz_seed_write("coop_wire", i, written, size + 1);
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
    if (size < 1 || size > 65536) {
        return 0;
    }
    uint8_t lane = (uint8_t)(data[0] & 3u);
    bool reliable = (data[0] & 4u) != 0;
    bool from_host = (data[0] & 8u) != 0;
    const uint8_t *packet = data + 1;
    uint32_t packet_size = (uint32_t)(size - 1);
    coop_wire_msg_t msg;
    if (!coop_wire_parse(packet, packet_size, lane, reliable, from_host, &msg)) {
        return 0;
    }
    uint8_t route_lane = 0;
    bool route_reliable = false;
    FUZZ_CHECK(coop_wire_route(msg.kind, &route_lane, &route_reliable) && route_lane == lane && route_reliable == reliable);
    /* coop_wire.h's directions: from the host any kind but HELLO; from a guest HELLO, RECORD and
       STATE only. */
    FUZZ_CHECK(from_host ? msg.kind != COOP_WIRE_HELLO
                         : (msg.kind == COOP_WIRE_HELLO || msg.kind == COOP_WIRE_RECORD || msg.kind == COOP_WIRE_STATE));
    FUZZ_CHECK(msg.size <= packet_size);
    if (msg.size > 0) {
        FUZZ_CHECK(msg.bytes >= packet && msg.bytes + msg.size <= packet + packet_size);
    }
    if (msg.kind == COOP_WIRE_HELLO && msg.protocol != COOP_SESSION_PROTOCOL) {
        return 0;
    }
    uint32_t again = coop_wire_write(&msg, written, sizeof(written));
    FUZZ_CHECK(again == packet_size && memcmp(written, packet, packet_size) == 0);
    coop_wire_msg_t back;
    FUZZ_CHECK(coop_wire_parse(written, again, lane, reliable, from_host, &back));
    FUZZ_CHECK(back.kind == msg.kind && back.tick == msg.tick && back.size == msg.size);
    return 0;
}
