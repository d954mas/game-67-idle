#include "features/body_sync/body_sync_table.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* A rotation is a unit within this, as the stub's wire allows. */
#define TABLE_UNIT_TOLERANCE 1e-3f

static void put_u16(uint8_t *out, uint16_t v) {
    out[0] = (uint8_t)v;
    out[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *out, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint16_t get_u16(const uint8_t *in) { return (uint16_t)(in[0] | (in[1] << 8)); }

static uint32_t get_u32(const uint8_t *in) { return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24); }

static void put_f32(uint8_t *out, float f) {
    uint32_t v;
    memcpy(&v, &f, sizeof(v));
    put_u32(out, v);
}

static float get_f32(const uint8_t *in) {
    uint32_t v = get_u32(in);
    float f;
    memcpy(&f, &v, sizeof(f));
    return f;
}

uint32_t body_sync_table_encode(const body_sync_table_entry_t *entries, uint32_t count, uint8_t *out, uint32_t capacity) {
    if (!out || count > BODY_SYNC_BODIES_MAX || (count > 0 && !entries) ||
        capacity < BODY_SYNC_TABLE_HEADER_BYTES + (uint64_t)count * BODY_SYNC_TABLE_ENTRY_BYTES) {
        return 0;
    }
    out[0] = BODY_SYNC_TABLE_VERSION;
    put_u16(out + 1, (uint16_t)count);
    for (uint32_t i = 0; i < count; i++) {
        const body_sync_table_entry_t *e = &entries[i];
        uint8_t *at = out + BODY_SYNC_TABLE_HEADER_BYTES + i * BODY_SYNC_TABLE_ENTRY_BYTES;
        put_u32(at, e->id);
        at[4] = e->seat;
        put_u16(at + 5, e->number);
        at[7] = (uint8_t)e->hold;
        put_u32(at + 8, e->holder);
        at[12] = e->flags;
        at[13] = e->base_kinematic ? 1u : 0u;
        at[14] = e->source;
        const float *f[4] = {e->position, e->rotation, e->velocity, e->angular};
        const int n[4] = {3, 4, 3, 3};
        uint8_t *p = at + 15;
        for (int k = 0; k < 4; k++) {
            for (int j = 0; j < n[k]; j++, p += 4) {
                put_f32(p, f[k][j]);
            }
        }
    }
    return BODY_SYNC_TABLE_HEADER_BYTES + count * BODY_SYNC_TABLE_ENTRY_BYTES;
}

void body_sync_table_entry(const uint8_t *data, uint32_t index, body_sync_table_entry_t *out) {
    const uint8_t *at = data + BODY_SYNC_TABLE_HEADER_BYTES + index * BODY_SYNC_TABLE_ENTRY_BYTES;
    out->id = get_u32(at);
    out->seat = at[4];
    out->number = get_u16(at + 5);
    out->hold = (body_sync_hold_t)at[7];
    out->holder = get_u32(at + 8);
    out->flags = at[12];
    out->base_kinematic = (at[13] & 1u) != 0;
    out->source = at[14];
    float *f[4] = {out->position, out->rotation, out->velocity, out->angular};
    const int n[4] = {3, 4, 3, 3};
    const uint8_t *p = at + 15;
    for (int k = 0; k < 4; k++) {
        for (int j = 0; j < n[k]; j++, p += 4) {
            f[k][j] = get_f32(p);
        }
    }
}

static bool refuse(char *why, size_t size, uint32_t index, const char *what) {
    if (why && size > 0) {
        snprintf(why, size, "table entry %u: %s", (unsigned)index, what);
    }
    return false;
}

static bool length_within(const float v[3], float limit) {
    float sum = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    return isfinite(sum) && sum <= limit * limit;
}

static bool id_in(uint32_t slots, body_sync_id_t id) { return body_sync_id_slot(id) < slots && body_sync_id_generation(id) != 0; }

bool body_sync_table_check(const uint8_t *data, uint32_t size, const body_sync_table_limits_t *limits, uint32_t *count, char *why,
                           size_t why_size) {
    if (count) {
        *count = 0;
    }
    if (!limits || !limits->scene_id || limits->slots > BODY_SYNC_BODIES_MAX || limits->spawn_base > limits->slots) {
        return refuse(why, why_size, 0, "the limits are out of range");
    }
    if (!data || size < BODY_SYNC_TABLE_HEADER_BYTES || data[0] != BODY_SYNC_TABLE_VERSION) {
        return refuse(why, why_size, 0, "a header of another version, or none");
    }
    uint32_t n = get_u16(data + 1);
    if (n > limits->slots || size != BODY_SYNC_TABLE_HEADER_BYTES + n * BODY_SYNC_TABLE_ENTRY_BYTES) {
        return refuse(why, why_size, 0, "a count past the slots or the size");
    }
    uint64_t named[BODY_SYNC_BODIES_MAX / 64] = {0};
    for (uint32_t i = 0; i < n; i++) {
        body_sync_table_entry_t e;
        body_sync_table_entry(data, i, &e);
        const uint8_t *at = data + BODY_SYNC_TABLE_HEADER_BYTES + i * BODY_SYNC_TABLE_ENTRY_BYTES;
        uint32_t slot = body_sync_id_slot(e.id);
        if (!id_in(limits->slots, e.id)) {
            return refuse(why, why_size, i, "a slot past the world, or generation 0");
        }
        if (named[slot / 64] & (1ull << (slot % 64))) {
            return refuse(why, why_size, i, "a body named twice");
        }
        named[slot / 64] |= 1ull << (slot % 64);
        if (e.seat >= limits->seats) {
            return refuse(why, why_size, i, "a seat past the session's");
        }
        if (at[7] > BODY_SYNC_HOLD_UNTIL_REST || (e.flags >> BODY_SYNC_FLAG_BITS) != 0 || (at[13] & ~1u) != 0) {
            return refuse(why, why_size, i, "a hold, flags or motion bits out of range");
        }
        if (e.holder != BODY_SYNC_ID_NONE && (!id_in(limits->slots, e.holder) || e.holder == e.id)) {
            return refuse(why, why_size, i, "a holder out of range, or the body itself");
        }
        if (e.source == BODY_SYNC_TABLE_SCENE) {
            if (slot >= limits->spawn_base || limits->scene_id(limits->context, slot) != e.id) {
                return refuse(why, why_size, i, "a scene body the joiner lacks");
            }
        } else if (e.source >= limits->template_count || slot < limits->spawn_base) {
            return refuse(why, why_size, i, "a spawn of no template, or below the spawned slots");
        }
        for (int k = 0; k < 3; k++) {
            if (!(e.position[k] >= limits->bounds_min[k] && e.position[k] <= limits->bounds_max[k])) {
                return refuse(why, why_size, i, "a position past the bounds or not a number");
            }
        }
        float q = e.rotation[0] * e.rotation[0] + e.rotation[1] * e.rotation[1] + e.rotation[2] * e.rotation[2] + e.rotation[3] * e.rotation[3];
        if (!(fabsf(sqrtf(q) - 1.0f) <= TABLE_UNIT_TOLERANCE)) {
            return refuse(why, why_size, i, "a rotation not a unit");
        }
        if (!length_within(e.velocity, limits->max_speed) || !length_within(e.angular, limits->max_spin)) {
            return refuse(why, why_size, i, "a speed or spin past its limit");
        }
    }
    /* A holder is a body the joiner binds from this very table: a carrier it lacks would hold
       the body kinematic with nothing to move it. */
    for (uint32_t i = 0; i < n; i++) {
        body_sync_id_t holder = get_u32(data + BODY_SYNC_TABLE_HEADER_BYTES + i * BODY_SYNC_TABLE_ENTRY_BYTES + 8);
        if (holder == BODY_SYNC_ID_NONE) {
            continue;
        }
        uint32_t slot = body_sync_id_slot(holder);
        bool found = false;
        for (uint32_t j = 0; j < n && !found && (named[slot / 64] & (1ull << (slot % 64))); j++) {
            found = get_u32(data + BODY_SYNC_TABLE_HEADER_BYTES + j * BODY_SYNC_TABLE_ENTRY_BYTES) == holder;
        }
        if (!found) {
            return refuse(why, why_size, i, "a holder the table does not name");
        }
    }
    if (count) {
        *count = n;
    }
    return true;
}
