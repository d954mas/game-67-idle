#include "coop_slots.h"

#include <string.h>

/* The order: the session's own messages first, since the guest's view of the seats depends on
   them; a due heartbeat before records and pieces; the game's state never waits for a heartbeat,
   since a state packet is one, but goes last otherwise, being replaced every tick. A record or
   a piece that lost a slot to another class holds a live claim: the heartbeat and the state each
   yield to it until a claim has had one turn, and records and pieces take turns among themselves. */

static bool reliable(coop_slot_class_t which) { return which == COOP_SLOT_RECORD || which == COOP_SLOT_PIECE; }

static bool live(const coop_slots_t *slots, coop_slot_class_t which) { return slots->claim[which] == COOP_SLOT_CLAIM_LIVE; }

void coop_slots_reset(coop_slots_t *slots, double give_up_s) {
    memset(slots, 0, sizeof(*slots));
    slots->last_reliable = COOP_SLOT_CLASSES;
    slots->give_up_s = give_up_s;
}

void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due) {
    if (which == COOP_SLOT_SESSION || which == COOP_SLOT_HEARTBEAT) {
        slots->due[which] = due;
    }
}

void coop_slots_want(coop_slots_t *slots, coop_slot_class_t which) {
    if (reliable(which)) {
        slots->tried_tick[which] = true;
        slots->missed[which] = 0;
    }
}

static void tried(coop_slots_t *slots, coop_slot_class_t which, coop_slot_claim_t claim) {
    slots->claim[which] = (uint8_t)claim;
    slots->offered[which] = false;
    slots->tried_tick[which] = true;
    slots->missed[which] = 0;
    slots->tried[which] = slots->taken;
}

/* A heartbeat or the state asks: it yields to live claims until one of them has had a turn since
   it first yielded, then goes, so it waits one claim's turn in a row at most. */
static bool holds_for_claims(coop_slots_t *slots, coop_slot_class_t holder) {
    if (!live(slots, COOP_SLOT_RECORD) && !live(slots, COOP_SLOT_PIECE)) {
        return false;
    }
    if (slots->yielded[holder] && slots->yielded_at[holder] != slots->claim_turns) {
        return false;
    }
    if (!slots->yielded[holder]) {
        slots->yielded[holder] = true;
        slots->yielded_at[holder] = slots->claim_turns;
    }
    for (coop_slot_class_t c = COOP_SLOT_RECORD; c <= COOP_SLOT_PIECE; c++) {
        slots->offered[c] = slots->offered[c] || live(slots, c);
    }
    return true;
}

bool coop_slots_ask(coop_slots_t *slots, coop_slot_class_t which) {
    switch (which) {
    case COOP_SLOT_SESSION:
        return true;
    case COOP_SLOT_HEARTBEAT:
        return slots->due[COOP_SLOT_HEARTBEAT] && !slots->due[COOP_SLOT_SESSION] && !holds_for_claims(slots, which);
    case COOP_SLOT_STATE:
        return !slots->due[COOP_SLOT_SESSION] && !holds_for_claims(slots, which);
    case COOP_SLOT_RECORD:
    case COOP_SLOT_PIECE: {
        const coop_slot_class_t other = which == COOP_SLOT_RECORD ? COOP_SLOT_PIECE : COOP_SLOT_RECORD;
        const bool held = slots->due[COOP_SLOT_SESSION] || (slots->due[COOP_SLOT_HEARTBEAT] && !slots->yielded[COOP_SLOT_HEARTBEAT]) ||
                          (live(slots, other) && slots->last_reliable == which);
        if (held) {
            tried(slots, which, COOP_SLOT_CLAIM_LIVE); /* lost the slot to another class */
            slots->strikes[which] = 0;
        }
        return !held;
    }
    default:
        return false;
    }
}

void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which) {
    if (which >= COOP_SLOT_CLASSES || which == COOP_SLOT_SESSION) {
        return; /* first whatever the turn: it takes no turn from the others */
    }
    slots->taken++;
    for (coop_slot_class_t c = COOP_SLOT_RECORD; c <= COOP_SLOT_PIECE; c++) {
        slots->offered[c] = false; /* whatever turn was offered went to this one */
    }
    if (reliable(which)) {
        tried(slots, which, COOP_SLOT_CLAIM_NONE);
        slots->strikes[which] = 0;
        slots->last_reliable = which;
        slots->claim_turns++;
    } else {
        slots->yielded[which] = false;
        slots->due[COOP_SLOT_HEARTBEAT] = false; /* any state packet answers a due heartbeat */
    }
}

void coop_slots_full(coop_slots_t *slots, coop_slot_class_t which) {
    if (!reliable(which)) {
        return;
    }
    /* Refused on a second yielded turn in a row, or refused again with no slot taken by anyone
       since it was spent: the link is short of room, not of a slot. Refused after another class
       took one: contention. */
    const bool contention = slots->taken != slots->tried[which];
    if (slots->offered[which]) {
        const bool spent = ++slots->strikes[which] >= 2U;
        tried(slots, which, spent ? COOP_SLOT_CLAIM_SPENT : COOP_SLOT_CLAIM_LIVE);
        if (spent) {
            slots->strikes[which] = 0;
            slots->claim_turns++;
        }
    } else if (slots->claim[which] == COOP_SLOT_CLAIM_SPENT && !contention) {
        tried(slots, which, COOP_SLOT_CLAIM_SPENT);
    } else {
        tried(slots, which, COOP_SLOT_CLAIM_LIVE);
        slots->strikes[which] = 0;
    }
}

void coop_slots_drop(coop_slots_t *slots, coop_slot_class_t which) {
    if (reliable(which)) {
        const bool own_turn = slots->offered[which];
        tried(slots, which, COOP_SLOT_CLAIM_NONE);
        slots->strikes[which] = 0;
        if (own_turn) {
            slots->claim_turns++;
        }
    }
}

void coop_slots_end_tick(coop_slots_t *slots, double now_s) {
    for (coop_slot_class_t c = COOP_SLOT_RECORD; c <= COOP_SLOT_PIECE; c++) {
        if (slots->tried_tick[c]) {
            slots->tried_s[c] = now_s;
        }
        /* Both bounds: the ticks keep a claim retried every frame however long the frames, the
           time ends one left behind however short they are, or however long. */
        if (live(slots, c) && !slots->tried_tick[c] && ++slots->missed[c] >= 2U && now_s - slots->tried_s[c] >= slots->give_up_s) {
            slots->claim[c] = COOP_SLOT_CLAIM_NONE;
            slots->offered[c] = false;
            slots->missed[c] = 0;
            slots->strikes[c] = 0;
        }
        slots->tried_tick[c] = false;
    }
}
