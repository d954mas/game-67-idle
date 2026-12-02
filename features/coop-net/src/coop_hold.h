#ifndef FEATURES_COOP_NET_COOP_HOLD_H
#define FEATURES_COOP_NET_COOP_HOLD_H

#include <stdbool.h>
#include <stdint.h>

/* What a guest holds back from the game between a baseline's cut and the baseline: records and
   the cuts that came after it, in arrival order, in one buffer of fixed size taken at create.
   Each entry costs its header and its bytes, so the cap bounds count and bytes at once. An
   entry handed out stays readable until the next push. */

enum {
    COOP_HOLD_ENTRY_BYTES = 9, /* cut flag 8, tick 32, size 32 */
};

typedef struct coop_hold {
    uint8_t *bytes;
    uint32_t cap;
    uint32_t used;
    uint32_t read; /* entries before it were handed out */
} coop_hold_t;

typedef struct coop_held {
    bool cut;
    uint32_t tick;
    const uint8_t *data;
    uint32_t size;
} coop_held_t;

/* False when the entry does not fit; nothing is taken then. */
bool coop_hold_push(coop_hold_t *hold, bool cut, uint32_t tick, const uint8_t *data, uint32_t size);
/* The oldest entry; false when none is held. */
bool coop_hold_peek(const coop_hold_t *hold, coop_held_t *out);
void coop_hold_pop(coop_hold_t *hold);
void coop_hold_clear(coop_hold_t *hold);

#endif
