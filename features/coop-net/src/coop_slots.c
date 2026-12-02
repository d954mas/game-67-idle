#include "coop_slots.h"

#include <string.h>

/* The order: the session's own messages first, since the guest's view of the seats depends on
   them. The game's state (or a due heartbeat), records and baseline pieces then take turns: of
   the classes waiting, the one served longest ago goes, so none is passed over twice in a row
   while it waits, whatever order the game calls them in. Ties go to the state, so the first
   heartbeat is never behind reliable work. */

static bool turn_taker(coop_slot_class_t which) { return which > COOP_SLOT_SESSION && which < COOP_SLOT_CLASSES; }

static bool waits(const coop_slots_t *slots, coop_slot_class_t which) {
    const uint8_t claim = slots->claim[which];
    return slots->here[which] || claim == COOP_SLOT_CLAIM_LIVE || (which == COOP_SLOT_STATE && slots->beat_due && claim != COOP_SLOT_CLAIM_SPENT);
}

/* Served before `than`, or as long ago and first in class order. */
static bool ahead(const coop_slots_t *slots, coop_slot_class_t which, coop_slot_class_t than) {
    const int32_t since = (int32_t)(slots->served[which] - slots->served[than]);
    return since < 0 || (since == 0 && which < than);
}

static bool someone_ahead(const coop_slots_t *slots, coop_slot_class_t which) {
    for (coop_slot_class_t c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
        if (c != which && waits(slots, c) && ahead(slots, c, which)) {
            return true;
        }
    }
    return false;
}

void coop_slots_reset(coop_slots_t *slots, double give_up_s) {
    memset(slots, 0, sizeof(*slots));
    slots->give_up_s = give_up_s;
}

void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due) {
    if (which == COOP_SLOT_SESSION) {
        slots->session_due = due;
    } else if (which == COOP_SLOT_STATE) {
        slots->beat_due = due;
    }
}

void coop_slots_want(coop_slots_t *slots, coop_slot_class_t which) {
    if (turn_taker(which)) {
        slots->here[which] = true;
        slots->tried_tick[which] = true;
        slots->missed[which] = 0;
    }
}

static void tried(coop_slots_t *slots, coop_slot_class_t which, coop_slot_claim_t claim) {
    slots->claim[which] = (uint8_t)claim;
    slots->here[which] = false;
    slots->offered[which] = false;
    slots->tried_tick[which] = true;
    slots->missed[which] = 0;
    slots->tried[which] = slots->taken;
}

static void had_turn(coop_slots_t *slots, coop_slot_class_t which) {
    slots->served[which] = ++slots->turns;
    slots->strikes[which] = 0;
}

bool coop_slots_free(const coop_slots_t *slots, coop_slot_class_t which) {
    if (which == COOP_SLOT_SESSION) {
        return true;
    }
    return turn_taker(which) && !slots->session_due && !someone_ahead(slots, which);
}

bool coop_slots_ask(coop_slots_t *slots, coop_slot_class_t which) {
    if (!turn_taker(which)) {
        return which == COOP_SLOT_SESSION;
    }
    slots->here[which] = false;
    if (coop_slots_free(slots, which)) {
        return true;
    }
    for (coop_slot_class_t c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
        if (c != which && waits(slots, c) && ahead(slots, c, which)) {
            slots->offered[c] = true;
        }
    }
    tried(slots, which, COOP_SLOT_CLAIM_LIVE); /* held back: it waits its turn */
    slots->strikes[which] = 0;
    return false;
}

void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which) {
    if (!turn_taker(which)) {
        return; /* the session goes first whatever the turn: it takes no turn from the others */
    }
    slots->taken++;
    for (coop_slot_class_t c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
        slots->offered[c] = false; /* whatever turn was given went to this one */
    }
    tried(slots, which, COOP_SLOT_CLAIM_NONE);
    had_turn(slots, which);
    if (which == COOP_SLOT_STATE) {
        slots->beat_due = false; /* any state packet answers a due heartbeat */
    }
}

void coop_slots_full(coop_slots_t *slots, coop_slot_class_t which) {
    if (!turn_taker(which)) {
        return;
    }
    /* Refused on a second turn given to it in a row with no slot taken by anyone since its last
       try, or refused again with none taken since it was spent: the link is short of room, not of
       a slot. Refused after another class took one: contention. */
    const bool contention = slots->taken != slots->tried[which];
    if (slots->offered[which] && !contention) {
        const bool spent = ++slots->strikes[which] >= 2U;
        const uint8_t strikes = slots->strikes[which];
        tried(slots, which, spent ? COOP_SLOT_CLAIM_SPENT : COOP_SLOT_CLAIM_LIVE);
        slots->strikes[which] = strikes;
        if (spent) {
            had_turn(slots, which);
        }
    } else if (slots->claim[which] == COOP_SLOT_CLAIM_SPENT && !contention) {
        tried(slots, which, COOP_SLOT_CLAIM_SPENT);
    } else {
        tried(slots, which, COOP_SLOT_CLAIM_LIVE);
        slots->strikes[which] = 0;
    }
}

void coop_slots_drop(coop_slots_t *slots, coop_slot_class_t which) {
    if (which != COOP_SLOT_RECORD && which != COOP_SLOT_PIECE) {
        return;
    }
    const bool own_turn = slots->offered[which];
    tried(slots, which, COOP_SLOT_CLAIM_NONE);
    slots->strikes[which] = 0;
    if (own_turn) {
        had_turn(slots, which);
    }
}

void coop_slots_end_tick(coop_slots_t *slots, double now_s) {
    for (coop_slot_class_t c = COOP_SLOT_STATE; c < COOP_SLOT_CLASSES; c++) {
        if (slots->tried_tick[c]) {
            slots->tried_s[c] = now_s;
        }
        /* Both bounds: the ticks keep a claim retried every frame however long the frames, the
           time ends one left behind however short they are, or however long. */
        if (slots->claim[c] == COOP_SLOT_CLAIM_LIVE && !slots->tried_tick[c] && ++slots->missed[c] >= 2U &&
            now_s - slots->tried_s[c] >= slots->give_up_s) {
            slots->claim[c] = COOP_SLOT_CLAIM_NONE;
            slots->offered[c] = false;
            slots->missed[c] = 0;
            slots->strikes[c] = 0;
        }
        slots->tried_tick[c] = false;
    }
}
