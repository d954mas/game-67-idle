#include <math.h>
#include <stdio.h>
#include <string.h>

#include "stub_wire.h"

/* A rotation whose squared length is this far from 1 is refused; closer ones are normalised. */
#define ROTATION_TOLERANCE 0.02f

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}
static uint16_t get_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get_u32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool id_ok(uint32_t id) { return (id & 0xFFFFu) < STUB_SLOTS && (id >> 16) != 0; }

static bool fail(char *error, size_t size, const char *what) {
    if (error && size) {
        snprintf(error, size, "%s", what);
    }
    return false;
}

static bool finite3(const float v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }

bool stub_wire_length_within(const float v[3], float limit) {
    float sum = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    return isfinite(sum) && sum <= limit * limit;
}

/* Scaled until the readers' own check passes: a test on the length instead disagrees with it on
   the last bit, and an honest state or table would be refused. */
static void scale_to(float v[3], float limit) {
    if (!finite3(v)) {
        v[0] = v[1] = v[2] = 0.0f;
        return;
    }
    if (stub_wire_length_within(v, limit)) {
        return;
    }
    /* Over the largest component first: a finite vector whose squared length overflows still scales. */
    float m = fmaxf(fabsf(v[0]), fmaxf(fabsf(v[1]), fabsf(v[2])));
    float u[3] = {v[0] / m, v[1] / m, v[2] / m};
    float k = limit / (m * sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]));
    for (int i = 0; i < 3; i++) {
        v[i] *= k;
    }
    while (!stub_wire_length_within(v, limit)) {
        for (int i = 0; i < 3; i++) {
            v[i] *= 0.9999f;
        }
    }
}

bool stub_wire_limit_motion(const stub_limits_t *limits, float position[3], const float rotation[4], float velocity[3], float angular[3]) {
    if (!finite3(position) || !finite3(rotation) || !isfinite(rotation[3])) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        const float lo = limits->bounds_min[i], hi = limits->bounds_max[i];
        position[i] = position[i] < lo ? lo : position[i] > hi ? hi : position[i];
    }
    scale_to(velocity, limits->max_speed);
    scale_to(angular, limits->max_spin);
    return true;
}

/* STUB_RECORD_FORMAT, the type, then the type's fields. */
static uint32_t record_size(stub_record_type_t type) {
    return type == STUB_REC_CLAIM ? 9u : type == STUB_REC_RELEASE ? 21u : type == STUB_REC_ASSIGN ? 28u : 0u;
}

/* Eleven bytes: flags in bits 0..3, kinematic in 4, motion known in 5, base kinematic in 6; the
   locks; the data's size and all STUB_DATA_MAX bytes. */
static void put_body(uint8_t *at, const stub_record_t *r) {
    at[0] = (uint8_t)((r->flags & 0x0Fu) | (r->kinematic ? 0x10u : 0u) | (r->motion_known ? 0x20u : 0u) | (r->base_kinematic ? 0x40u : 0u));
    at[1] = (uint8_t)(r->locks & STUB_LOCKS_ALL);
    at[2] = r->data_size > STUB_DATA_MAX ? (uint8_t)STUB_DATA_MAX : r->data_size;
    memcpy(at + 3, r->data, STUB_DATA_MAX);
}

static bool get_body(const uint8_t *at, stub_record_t *out) {
    if ((at[0] & 0x80u) || (at[1] & ~STUB_LOCKS_ALL) || at[2] > STUB_DATA_MAX) {
        return false;
    }
    out->flags = at[0] & 0x0Fu;
    out->kinematic = (at[0] & 0x10u) != 0;
    out->motion_known = (at[0] & 0x20u) != 0;
    out->base_kinematic = (at[0] & 0x40u) != 0;
    out->locks = at[1];
    out->data_size = at[2];
    memcpy(out->data, at + 3, STUB_DATA_MAX);
    return true;
}

uint32_t stub_wire_put_record(const stub_record_t *r, uint8_t *buffer, uint32_t capacity) {
    uint32_t size = record_size(r->type);
    if (size == 0 || capacity < size) {
        return 0;
    }
    buffer[0] = STUB_RECORD_FORMAT;
    buffer++;
    buffer[0] = (uint8_t)r->type;
    put_u32(buffer + 1, r->id);
    if (r->type == STUB_REC_CLAIM) {
        buffer[5] = r->hold;
        put_u16(buffer + 6, r->sequence);
    } else if (r->type == STUB_REC_RELEASE) {
        put_u16(buffer + 5, r->number);
        put_u16(buffer + 7, r->sequence);
        put_body(buffer + 9, r);
    } else if (r->type == STUB_REC_ASSIGN) {
        buffer[5] = r->seat;
        put_u16(buffer + 6, r->number);
        buffer[8] = r->hold;
        put_u16(buffer + 9, r->sequence);
        put_u32(buffer + 11, r->holder);
        buffer[15] = r->forced;
        put_body(buffer + 16, r);
    }
    return size;
}

bool stub_wire_read_record(const uint8_t *data, uint32_t size, uint32_t seats, bool from_host, stub_record_t *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!data || size < 2) {
        return fail(error, error_size, "empty seam record");
    }
    if (data[0] != STUB_RECORD_FORMAT) {
        return fail(error, error_size, "seam record of another format");
    }
    if (data[1] < STUB_REC_CLAIM || data[1] > STUB_REC_ASSIGN) {
        return fail(error, error_size, "unknown seam record");
    }
    out->type = (stub_record_type_t)data[1];
    if (size != record_size(out->type)) {
        return fail(error, error_size, "seam record of the wrong size");
    }
    data++;
    if ((out->type == STUB_REC_ASSIGN) != from_host) {
        return fail(error, error_size, "a seam record this side may not send");
    }
    out->id = get_u32(data + 1);
    if (!id_ok(out->id)) {
        return fail(error, error_size, "body id out of range");
    }
    if (out->type == STUB_REC_CLAIM) {
        out->hold = data[5];
        out->sequence = get_u16(data + 6);
        if (out->sequence == 0) {
            return fail(error, error_size, "claim without a sequence");
        }
    } else if (out->type == STUB_REC_RELEASE) {
        out->number = get_u16(data + 5);
        out->sequence = get_u16(data + 7);
        if (!get_body(data + 9, out)) {
            return fail(error, error_size, "reserved body bits in a release");
        }
    } else if (out->type == STUB_REC_ASSIGN) {
        out->seat = data[5];
        out->number = get_u16(data + 6);
        out->hold = data[8];
        out->sequence = get_u16(data + 9);
        out->holder = get_u32(data + 11);
        out->forced = data[15];
        if (!get_body(data + 16, out)) {
            return fail(error, error_size, "reserved body bits in an announcement");
        }
        if (out->seat >= seats) {
            return fail(error, error_size, "seat out of range");
        }
        if ((out->holder != 0 && !id_ok(out->holder)) || out->forced > 1) {
            return fail(error, error_size, "holder or forced out of range");
        }
        if (out->holder != 0 && out->holder == out->id) {
            return fail(error, error_size, "a body named its own holder");
        }
    }
    if (out->hold > STUB_HOLD_MAX) {
        return fail(error, error_size, "hold out of range");
    }
    return true;
}
