#ifndef FEATURES_VOICE_CHAT_VOICE_WIRE_H
#define FEATURES_VOICE_CHAT_VOICE_WIRE_H

#include <stdbool.h>
#include <stdint.h>

/* A voice packet, little-endian:
   byte 0    bits 7..5 wire version, bits 4..0 speaker slot (the hub stamps it)
   byte 1    bits 7..2 codec id, bits 1..0 reserved, zero
   byte 2-3  sequence per speaker, advanced only by a send, forwarded unchanged
   byte 4..  backend payload, 1..VOICE_WIRE_PAYLOAD_MAX bytes */

enum {
    VOICE_WIRE_VERSION = 1,
    VOICE_WIRE_HEADER = 4,
    VOICE_WIRE_PAYLOAD_MAX = 1024,
    VOICE_WIRE_PACKET_MAX = VOICE_WIRE_HEADER + VOICE_WIRE_PAYLOAD_MAX,
};

typedef struct voice_wire_packet {
    uint8_t slot;
    uint8_t codec;
    uint16_t sequence;
    const uint8_t *payload;
    uint32_t payload_size;
} voice_wire_packet_t;

static inline void voice_wire_write_header(uint8_t *out, uint8_t slot, uint8_t codec, uint16_t sequence) {
    out[0] = (uint8_t)((VOICE_WIRE_VERSION << 5) | (slot & 0x1Fu));
    out[1] = (uint8_t)((codec & 0x3Fu) << 2);
    out[2] = (uint8_t)sequence;
    out[3] = (uint8_t)(sequence >> 8);
}

static inline void voice_wire_stamp(uint8_t *packet, uint8_t slot) { packet[0] = (uint8_t)((packet[0] & 0xE0u) | (slot & 0x1Fu)); }

static inline bool voice_wire_parse(const void *data, uint32_t size, voice_wire_packet_t *out) {
    const uint8_t *bytes = (const uint8_t *)data;
    if (bytes == 0 || size <= VOICE_WIRE_HEADER || size > VOICE_WIRE_PACKET_MAX) return false;
    if ((bytes[0] >> 5) != VOICE_WIRE_VERSION || (bytes[1] & 0x3u) != 0u) return false;
    out->slot = (uint8_t)(bytes[0] & 0x1Fu);
    out->codec = (uint8_t)(bytes[1] >> 2);
    out->sequence = (uint16_t)(bytes[2] | (bytes[3] << 8));
    out->payload = bytes + VOICE_WIRE_HEADER;
    out->payload_size = size - VOICE_WIRE_HEADER;
    return true;
}

#endif
