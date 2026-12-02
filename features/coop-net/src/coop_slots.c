#include "coop_slots.h"

#include <string.h>

/* The order: past the handshake an overdue state first, ahead of everything, so a heartbeat
   leaves within two heartbeats and one slot release however many messages or holders wait. Never
   two slots running: a link that frees a slot only every two heartbeats would otherwise carry
   nothing else, so the slot after a state that went ahead goes by the order below. Then the
   session's own messages, since the guest's view of the seats depends on them. The state (or a due heartbeat), records and baseline pieces then rank by when they last
   transmitted: the first that waits holds the turn and keeps it until it transmits, however long
   the link takes to free a slot, up to the hold limit. A rank list, not stamps, so nothing wraps.
   The state ranks first at the start, so the first heartbeat is never behind reliable work. */

static bool ranked(coop_slot_class_t which) { return which > COOP_SLOT_SESSION && which < COOP_SLOT_CLASSES; }

static bool waits(const coop_slots_t *slots, coop_slot_class_t which) {
    return slots->here[which] || slots->claim[which] || (which == COOP_SLOT_STATE && slots->beat_due);
}

static coop_slot_class_t holder(const coop_slots_t *slots) {
    for (int i = 0; i < COOP_SLOT_RANKED; i++) {
        if (waits(slots, slots->order[i])) {
            return slots->order[i];
        }
    }
    return COOP_SLOT_CLASSES;
}

static void to_back(coop_slots_t *slots, coop_slot_class_t which) {
    int at = 0;
    while (at < COOP_SLOT_RANKED && slots->order[at] != which) {
        at++;
    }
    for (; at + 1 < COOP_SLOT_RANKED; at++) {
        slots->order[at] = slots->order[at + 1];
    }
    slots->order[COOP_SLOT_RANKED - 1] = which;
}

void coop_slots_reset(coop_slots_t *slots, double give_up_s, double hold_s) {
    memset(slots, 0, sizeof(*slots));
    slots->order[0] = COOP_SLOT_STATE;
    slots->order[1] = COOP_SLOT_RECORD;
    slots->order[2] = COOP_SLOT_PIECE;
    slots->holder = COOP_SLOT_CLASSES;
    slots->give_up_s = give_up_s;
    slots->hold_s = hold_s;
}

void coop_slots_overdue(coop_slots_t *slots, bool overdue) { slots->beat_overdue = overdue; }

void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due) {
    if (which == COOP_SLOT_SESSION) {
        slots->session_due = due;
    } else if (which == COOP_SLOT_STATE) {
        slots->beat_due = due;
    }
}

static void tried(coop_slots_t *slots, coop_slot_class_t which, bool claim) {
    slots->claim[which] = claim;
    slots->here[which] = false;
    slots->tried_tick[which] = true;
    slots->missed[which] = 0;
}

void coop_slots_want(coop_slots_t *slots, coop_slot_class_t which) {
    if (ranked(which)) {
        slots->here[which] = true;
        slots->tried_tick[which] = true;
        slots->missed[which] = 0;
    }
}

static bool turn_of(const coop_slots_t *slots, coop_slot_class_t which) {
    for (int i = 0; i < COOP_SLOT_RANKED && slots->order[i] != which; i++) {
        if (waits(slots, slots->order[i])) {
            return false;
        }
    }
    return true;
}

bool coop_slots_free(const coop_slots_t *slots, coop_slot_class_t which) {
    if (slots->beat_overdue && !slots->beat_jumped) {
        return which == COOP_SLOT_STATE;
    }
    if (which == COOP_SLOT_SESSION) {
        return true;
    }
    if (!ranked(which) || slots->session_due) {
        return false;
    }
    return turn_of(slots, which);
}

bool coop_slots_ask(coop_slots_t *slots, coop_slot_class_t which) {
    if (!ranked(which)) {
        return which == COOP_SLOT_SESSION && coop_slots_free(slots, which);
    }
    slots->here[which] = false;
    if (coop_slots_free(slots, which)) {
        return true;
    }
    tried(slots, which, true); /* held back: it waits its turn */
    return false;
}

void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which) {
    slots->beat_jumped = which == COOP_SLOT_STATE && slots->beat_overdue;
    if (!ranked(which)) {
        return; /* the session goes first whatever the order: it takes no turn from the others */
    }
    tried(slots, which, false);
    to_back(slots, which);
    if (which == COOP_SLOT_STATE) {
        slots->beat_due = false; /* any state packet answers a due heartbeat */
        slots->beat_overdue = false;
    }
    if (slots->holder == which) {
        slots->holder = COOP_SLOT_CLASSES;
        slots->holder_past = false;
    }
}

static bool past_hold(const coop_slots_t *slots) { return slots->holder_ticks >= 2U && slots->now_s - slots->holder_s >= slots->hold_s; }

static void pass_turn(coop_slots_t *slots) {
    to_back(slots, slots->holder); /* its claim stays */
    slots->holder = COOP_SLOT_CLASSES;
    slots->holder_past = false;
}

void coop_slots_full(coop_slots_t *slots, coop_slot_class_t which) {
    if (ranked(which)) {
        tried(slots, which, true);
    }
}

void coop_slots_drop(coop_slots_t *slots, coop_slot_class_t which) {
    if (which == COOP_SLOT_RECORD || which == COOP_SLOT_PIECE) {
        tried(slots, which, false);
    }
}

void coop_slots_end_tick(coop_slots_t *slots, double now_s) {
    slots->now_s = now_s;
    for (coop_slot_class_t c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
        if (slots->tried_tick[c]) {
            slots->tried_s[c] = now_s;
        }
        /* Both bounds, for the give-up and the hold limit alike: the ticks keep a class asking
           every frame however long the frames, the time ends a wait however short they are. */
        if (slots->claim[c] && !slots->tried_tick[c] && ++slots->missed[c] >= 2U && now_s - slots->tried_s[c] >= slots->give_up_s) {
            slots->claim[c] = false;
            slots->missed[c] = 0;
        }
        slots->tried_tick[c] = false;
    }
    const coop_slot_class_t now_holding = holder(slots);
    if (now_holding != slots->holder) {
        slots->holder = now_holding;
        slots->holder_s = now_s;
        slots->holder_ticks = 0;
        slots->holder_past = false;
    } else if (now_holding != COOP_SLOT_CLASSES) {
        slots->holder_ticks++;
        /* A holder passes a whole tick after it reached the limit, whatever held it back: one that
           asks every tick still gets the slot that frees on the tick it reached it. */
        if (slots->holder_past) {
            pass_turn(slots);
        } else {
            slots->holder_past = past_hold(slots);
        }
    }
}
