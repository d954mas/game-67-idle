#include <math.h>
#include <string.h>

#include "sync_receiver.h"

void sync_receiver_init(sync_receiver_t *r, uint32_t tick_hz, float max_speed) {
    memset(r, 0, sizeof(*r));
    r->dt = 1.0f / (float)(tick_hz ? tick_hz : 60u);
    r->max_speed = max_speed;
}

void sync_receiver_forget(sync_receiver_t *r, uint16_t slot) {
    if (slot < BODY_SYNC_BODIES_MAX) {
        memset(&r->bodies[slot], 0, sizeof(r->bodies[slot]));
    }
}

static bool tick_newer(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
static bool epoch_newer(uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - b) > 0; }

void sync_receiver_forget_seat(sync_receiver_t *r, uint8_t seat, bool keep_states) {
    if (seat >= BODY_SYNC_SEATS_MAX) {
        return;
    }
    for (uint32_t slot = 0; slot < BODY_SYNC_BODIES_MAX; slot++) {
        sync_received_t *b = &r->bodies[slot];
        if ((b->has || b->block) && b->from == seat) {
            if (keep_states) {
                b->ordered = false;
            } else {
                memset(b, 0, sizeof(*b));
            }
        }
    }
}

bool sync_receiver_accept(const sync_receiver_t *r, uint16_t slot, uint8_t owner, uint16_t epoch, uint32_t tick) {
    if (slot >= BODY_SYNC_BODIES_MAX) {
        return false;
    }
    const sync_received_t *b = &r->bodies[slot];
    if (!b->ordered || epoch_newer(epoch, b->epoch)) {
        return true;
    }
    return epoch == b->epoch && owner == b->owner && tick_newer(tick, b->tick);
}

static void order(sync_received_t *b, uint8_t from, uint32_t tick, const sync_record_t *record) {
    b->ordered = true;
    b->from = from;
    b->owner = record->owner;
    b->epoch = record->epoch;
    b->tick = tick;
}

static void keep_block(sync_received_t *b, const sync_record_t *record) {
    sync_rare_t data = b->newest.rare;
    b->newest.rare = record->rare;
    if (!record->rare.has_data) {
        b->newest.rare.has_data = b->block && data.has_data;
        b->newest.rare.data_size = data.data_size;
        memcpy(b->newest.rare.data, data.data, sizeof(data.data));
    }
    b->block = true;
}

void sync_receiver_store(sync_receiver_t *r, uint8_t from, uint32_t tick, const sync_record_t *record) {
    if (record->slot >= BODY_SYNC_BODIES_MAX) {
        return;
    }
    sync_received_t *b = &r->bodies[record->slot];
    bool same_line = b->has && b->ordered && b->from == from && b->owner == record->owner && b->epoch == record->epoch;
    if (record->sim || record->at_rest) {
        memcpy(b->velocity, record->velocity, sizeof(b->velocity));
        memcpy(b->angular, record->angular, sizeof(b->angular));
    } else if (same_line) {
        float span = (float)(uint32_t)(tick - b->pose_tick) * r->dt;
        for (int i = 0; i < 3; i++) {
            b->velocity[i] = (record->position[i] - b->newest.position[i]) / span;
        }
        sync_limit3(b->velocity, r->max_speed);
        memset(b->angular, 0, sizeof(b->angular));
    } else {
        memset(b->velocity, 0, sizeof(b->velocity));
        memset(b->angular, 0, sizeof(b->angular));
    }
    sync_rare_t rare = b->newest.rare;
    b->newest = *record;
    b->newest.rare = rare;
    keep_block(b, record);
    b->has = true;
    b->pose_tick = tick;
    order(b, from, tick, record);
}

void sync_receiver_store_block(sync_receiver_t *r, uint8_t from, uint32_t tick, const sync_record_t *record) {
    if (record->slot >= BODY_SYNC_BODIES_MAX) {
        return;
    }
    sync_received_t *b = &r->bodies[record->slot];
    /* Its tick moves without a pose: a velocity estimated across it would divide an old
       displacement by one tick. */
    memset(b->velocity, 0, sizeof(b->velocity));
    memset(b->angular, 0, sizeof(b->angular));
    keep_block(b, record);
    order(b, from, tick, record);
}
