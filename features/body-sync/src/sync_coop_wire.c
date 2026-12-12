#include "sync_coop_wire.h"

#include <math.h>
#include <stdio.h>

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool refuse(char *why, size_t why_size, const char *text) {
    if (why && why_size > 0) {
        snprintf(why, why_size, "%s", text);
    }
    return false;
}

uint32_t sync_coop_write_spawn(const body_sync_table_entry_t *entry, uint8_t *out, uint32_t capacity) {
    if (!entry || entry->holder != BODY_SYNC_ID_NONE || capacity < 2u) {
        return 0;
    }
    uint32_t size = body_sync_table_encode(entry, 1, out + 2, capacity - 2u);
    if (size == 0) {
        return 0;
    }
    out[0] = SYNC_COOP_FAMILY_SEAM;
    out[1] = SYNC_COOP_SPAWN;
    return size + 2u;
}

uint32_t sync_coop_write_unbind(body_sync_id_t id, uint8_t *out, uint32_t capacity) {
    if (capacity < 6u) {
        return 0;
    }
    out[0] = SYNC_COOP_FAMILY_SEAM;
    out[1] = SYNC_COOP_UNBIND;
    put32(out + 2, id);
    return 6u;
}

uint32_t sync_coop_write_character(uint8_t seat, body_sync_id_t id, uint8_t *out, uint32_t capacity) {
    if (capacity < 7u) {
        return 0;
    }
    out[0] = SYNC_COOP_FAMILY_SEAM;
    out[1] = SYNC_COOP_CHARACTER;
    out[2] = seat;
    put32(out + 3, id);
    return 7u;
}

static bool id_in_world(body_sync_id_t id, const body_sync_table_limits_t *limits) {
    return body_sync_id_generation(id) != 0 && body_sync_id_slot(id) < limits->slots;
}

bool sync_coop_read_seam(const uint8_t *data, uint32_t size, const body_sync_table_limits_t *limits, sync_coop_seam_t *out, char *why,
                         size_t why_size) {
    if (!data || !limits || !out || size < 2u || data[0] != SYNC_COOP_FAMILY_SEAM) {
        return refuse(why, why_size, "not a seam record");
    }
    *out = (sync_coop_seam_t){.kind = data[1]};
    switch (data[1]) {
    case SYNC_COOP_SPAWN: {
        uint32_t count = 0;
        if (!body_sync_table_check(data + 2, size - 2u, limits, &count, why, why_size)) {
            return false;
        }
        if (count != 1u) {
            return refuse(why, why_size, "a spawn names one body");
        }
        body_sync_table_entry(data + 2, 0, &out->entry);
        if (out->entry.source == BODY_SYNC_TABLE_SCENE) {
            return refuse(why, why_size, "a spawn names a template");
        }
        /* The check let the length be off by its tolerance, which keeps it far from zero. */
        float *q = out->entry.rotation;
        const float length = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        for (int k = 0; k < 4; k++) {
            q[k] /= length;
        }
        return true;
    }
    case SYNC_COOP_UNBIND:
        if (size != 6u) {
            return refuse(why, why_size, "an unbind is 6 bytes");
        }
        out->id = get32(data + 2);
        return id_in_world(out->id, limits) ? true : refuse(why, why_size, "an unbind names no body of the world");
    case SYNC_COOP_CHARACTER:
        if (size != 7u) {
            return refuse(why, why_size, "a character is 7 bytes");
        }
        out->seat = data[2];
        out->id = get32(data + 3);
        if (out->seat >= limits->seats) {
            return refuse(why, why_size, "a character's seat is past the session's");
        }
        return out->id == BODY_SYNC_ID_NONE || id_in_world(out->id, limits) ? true : refuse(why, why_size, "a character names no body of the world");
    default:
        return refuse(why, why_size, "an unknown seam record");
    }
}
