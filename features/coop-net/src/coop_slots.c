#include "coop_slots.h"

#include <string.h>

/* The order: the session's own messages first, since the guest's view of the seats depends on
   them. A due heartbeat next, but never twice in a row while reliable work waits, so it goes at
   least every second slot and the reliable work in between; records and baseline pieces take
   turns among themselves. The game's state last: it is replaced every tick, the rest is not. */

void coop_slots_reset(coop_slots_t *slots, double wait_s) {
    memset(slots, 0, sizeof(*slots));
    slots->last = COOP_SLOT_CLASSES;
    slots->last_reliable = COOP_SLOT_CLASSES;
    slots->wait_s = wait_s;
}

void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due) {
    if (which < COOP_SLOT_CLASSES) {
        slots->waiting[which] = due;
    }
}

bool coop_slots_waiting(const coop_slots_t *slots, coop_slot_class_t which, double now_s) {
    if (which >= COOP_SLOT_CLASSES || !slots->waiting[which]) {
        return false;
    }
    if (which == COOP_SLOT_SESSION || which == COOP_SLOT_HEARTBEAT) {
        return true; /* held by a condition the caller restates, not by a refusal */
    }
    return now_s - slots->since_s[which] < slots->wait_s;
}

static bool reliable_waits(const coop_slots_t *slots, double now_s) {
    return coop_slots_waiting(slots, COOP_SLOT_RECORD, now_s) || coop_slots_waiting(slots, COOP_SLOT_PIECE, now_s);
}

bool coop_slots_may(const coop_slots_t *slots, coop_slot_class_t which, double now_s) {
    if (which >= COOP_SLOT_CLASSES) {
        return false;
    }
    if (which == COOP_SLOT_SESSION) {
        return true;
    }
    if (coop_slots_waiting(slots, COOP_SLOT_SESSION, now_s)) {
        return false;
    }
    const bool beat_waits = coop_slots_waiting(slots, COOP_SLOT_HEARTBEAT, now_s);
    switch (which) {
    case COOP_SLOT_HEARTBEAT:
        return !(slots->last == COOP_SLOT_HEARTBEAT && reliable_waits(slots, now_s));
    case COOP_SLOT_RECORD:
    case COOP_SLOT_PIECE: {
        if (beat_waits && slots->last != COOP_SLOT_HEARTBEAT) {
            return false;
        }
        const coop_slot_class_t other = which == COOP_SLOT_RECORD ? COOP_SLOT_PIECE : COOP_SLOT_RECORD;
        return !(coop_slots_waiting(slots, other, now_s) && slots->last_reliable == which);
    }
    case COOP_SLOT_STATE:
        return !beat_waits && !reliable_waits(slots, now_s);
    default:
        return false;
    }
}

void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which) {
    if (which >= COOP_SLOT_CLASSES) {
        return;
    }
    slots->waiting[which] = false;
    if (which == COOP_SLOT_SESSION) {
        return; /* first whatever the turn: it takes no turn from the others */
    }
    slots->last = which;
    if (which == COOP_SLOT_RECORD || which == COOP_SLOT_PIECE) {
        slots->last_reliable = which;
    }
}

void coop_slots_refused(coop_slots_t *slots, coop_slot_class_t which, double now_s) {
    if (which == COOP_SLOT_RECORD || which == COOP_SLOT_PIECE) {
        slots->waiting[which] = true;
        slots->since_s[which] = now_s;
    }
}
