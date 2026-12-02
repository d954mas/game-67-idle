#include "coop_hold.h"

#include <string.h>

static void put_u32(uint8_t *at, uint32_t value) {
    for (int i = 0; i < 4; i++) {
        at[i] = (uint8_t)(value >> (8 * i));
    }
}

static uint32_t get_u32(const uint8_t *at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

bool coop_hold_push(coop_hold_t *hold, bool cut, uint32_t tick, const uint8_t *data, uint32_t size) {
    /* Entries handed out are gone from the game's view once it polls again, which is when a push
       can come: their room is reused. */
    if (hold->read > 0) {
        memmove(hold->bytes, hold->bytes + hold->read, hold->used - hold->read);
        hold->used -= hold->read;
        hold->read = 0;
    }
    if (size > hold->cap || hold->cap - hold->used < COOP_HOLD_ENTRY_BYTES || hold->cap - hold->used - COOP_HOLD_ENTRY_BYTES < size) {
        return false;
    }
    uint8_t *at = hold->bytes + hold->used;
    at[0] = cut ? 1U : 0U;
    put_u32(at + 1, tick);
    put_u32(at + 5, size);
    if (size > 0) {
        memcpy(at + COOP_HOLD_ENTRY_BYTES, data, size);
    }
    hold->used += COOP_HOLD_ENTRY_BYTES + size;
    return true;
}

bool coop_hold_peek(const coop_hold_t *hold, coop_held_t *out) {
    if (hold->read >= hold->used) {
        return false;
    }
    const uint8_t *at = hold->bytes + hold->read;
    out->cut = at[0] != 0;
    out->tick = get_u32(at + 1);
    out->size = get_u32(at + 5);
    out->data = at + COOP_HOLD_ENTRY_BYTES;
    return true;
}

void coop_hold_pop(coop_hold_t *hold) {
    coop_held_t held;
    if (coop_hold_peek(hold, &held)) {
        hold->read += COOP_HOLD_ENTRY_BYTES + held.size;
    }
}

void coop_hold_clear(coop_hold_t *hold) {
    hold->used = 0;
    hold->read = 0;
}
