#ifndef BODY_SYNC_STUB_WIRE_H
#define BODY_SYNC_STUB_WIRE_H

/* The seam's reliable records and the motion limits every reader of untrusted motion shares:
   every field raw and little-endian, so a reader of a capture sees the numbers. Box3D-free, so
   its parser is fuzzed alone under sanitizers. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


enum {
    STUB_DATA_MAX = 8, /* BODY_SYNC_DATA_MAX; asserted in the seam */
    /* The locks byte: linear x y z, angular x y z from bit 0; bits 6 and 7 are refused. */
    STUB_LOCKS_ALL = 0x3F,
    STUB_RECORD_FORMAT = 0xC3, /* a seam record's first byte: one of another format is refused whole */
    STUB_RECORD_BYTES_MAX = 28,
    STUB_HOLD_MAX = 1, /* body_sync_hold_t's largest, BODY_SYNC_HOLD_UNTIL_SETTLED */
    STUB_SLOTS = 1024, /* BODY_SYNC_BODIES_MAX; asserted in the seam */
};

/* What a peer's numbers must stay within: the seam's config. */
typedef struct stub_limits {
    float bounds_min[3];
    float bounds_max[3];
    float max_speed;
    float max_spin;
} stub_limits_t;

/* The one speed check of every reader of untrusted motion: the squared length within the limit's
   square, a finite sum; stub_wire_limit_motion scales until it passes. */
bool stub_wire_length_within(const float v[3], float limit);
/* Brings what this side is about to write inside the limits, so it always passes the peer's
   checks and FORMAT meets only a peer that breaks the rules: a position is clamped to the box,
   a velocity or spin scaled down to its limit, a velocity that is not a number sent as rest.
   False when the pose itself is not a number: that body is not written at all. */
bool stub_wire_limit_motion(const stub_limits_t *limits, float position[3], const float rotation[4], float velocity[3], float angular[3]);

typedef enum stub_record_type {
    STUB_REC_CLAIM = 1, /* guest to host: id, hold, sequence */
    STUB_REC_RELEASE,   /* guest to host: id, the number it saw, its last claim's sequence */
    /* host to a guest: id, seat, number, hold, holder, forced, the claim of that guest it answers */
    STUB_REC_ASSIGN,
} stub_record_type_t;

typedef struct stub_record {
    stub_record_type_t type;
    uint32_t id;
    uint8_t seat;
    uint16_t number;   /* RELEASE: the sender's; ASSIGN: the new one */
    uint8_t hold;
    uint16_t sequence; /* CLAIM: the claim's; RELEASE: the last claim's; ASSIGN: the answered claim's, 0 when none */
    uint32_t holder;   /* ASSIGN */
    uint8_t forced;    /* ASSIGN: the move answers no claim */
    /* RELEASE and ASSIGN: the body as its owner left it, so a handover never waits for the
       unreliable state that would carry them. motion_known false: the sender never saw it. */
    uint8_t flags;
    bool motion_known;
    bool kinematic;
    bool base_kinematic; /* always known: the bind's type until its owner sets another */
    uint8_t locks;
    uint8_t data_size; /* the body's opaque bytes, as flags travel */
    uint8_t data[STUB_DATA_MAX];
} stub_record_t;

uint32_t stub_wire_put_record(const stub_record_t *record, uint8_t *buffer, uint32_t capacity);
bool stub_wire_read_record(const uint8_t *data, uint32_t size, uint32_t seats, bool from_host, stub_record_t *out, char *error, size_t error_size);

#endif
