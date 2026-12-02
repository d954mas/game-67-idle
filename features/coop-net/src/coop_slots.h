#ifndef FEATURES_COOP_NET_COOP_SLOTS_H
#define FEATURES_COOP_NET_COOP_SLOTS_H

#include <stdbool.h>
#include <stdint.h>

/* Who may take a path's next message slot: pure logic, one per path, no session or link. The
   caller asks before it tries the link and reports how the try ended; the order lives here alone
   (coop_slots.c). Fairness is counted in turns, so it holds whatever the frame spacing; time only
   bounds how long a claim the game left behind holds anyone back. */

typedef enum coop_slot_class {
    COOP_SLOT_SESSION = 0, /* the session's own messages waiting in an outbox */
    COOP_SLOT_STATE,       /* a state packet: the game's, or an empty one when a heartbeat is due */
    COOP_SLOT_RECORD,      /* a game record */
    COOP_SLOT_PIECE,       /* a baseline piece */
    COOP_SLOT_CLASSES,
} coop_slot_class_t;

/* A class's claim on the next slot. LIVE: it was held back or lost a slot to another class, so
   it takes its turn before any class served since it was. SPENT: the link refused it on two turns
   given to it in a row, which is backpressure, not contention: it holds back no one. A slot freed
   for it may reach the link only once the peer has read what was sent before, so one refused
   turn is not yet backpressure. */
typedef enum coop_slot_claim {
    COOP_SLOT_CLAIM_NONE = 0,
    COOP_SLOT_CLAIM_LIVE,
    COOP_SLOT_CLAIM_SPENT,
} coop_slot_claim_t;

typedef struct coop_slots {
    bool session_due;                   /* the outbox holds the session's own messages */
    bool beat_due;                      /* a heartbeat is due: demand of STATE's */
    bool here[COOP_SLOT_CLASSES];       /* asking in the caller's current call */
    uint8_t claim[COOP_SLOT_CLASSES];   /* a coop_slot_claim_t */
    bool offered[COOP_SLOT_CLASSES];    /* another class was held back for it, and no slot taken since */
    uint8_t strikes[COOP_SLOT_CLASSES]; /* refused on turns given to it, in a row */
    bool tried_tick[COOP_SLOT_CLASSES]; /* tried since the last coop_slots_end_tick */
    uint32_t missed[COOP_SLOT_CLASSES]; /* ends of tick in a row a live claim was not tried */
    double tried_s[COOP_SLOT_CLASSES];  /* the last end of tick it had been tried by */
    uint32_t tried[COOP_SLOT_CLASSES];  /* `taken` when the class last tried */
    uint32_t served[COOP_SLOT_CLASSES]; /* `turns` at the class's last turn */
    uint32_t taken;                     /* slots taken on the path */
    uint32_t turns;                     /* turns had: a slot, or spent or dropped on a turn given */
    double give_up_s;                   /* a live claim not tried for this long, and two ticks, is given up */
} coop_slots_t;

void coop_slots_reset(coop_slots_t *slots, double give_up_s);
/* SESSION: the outbox is not empty. STATE: a heartbeat is due. The caller restates both before
   asking. */
void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due);
/* STATE, RECORD or PIECE is asking now: stated on entry, before a due heartbeat is decided in the
   same call, so a class whose turn it is is not passed over by it. */
void coop_slots_want(coop_slots_t *slots, coop_slot_class_t which);
/* True when `which` may try the link now. A class held back keeps a live claim. */
bool coop_slots_ask(coop_slots_t *slots, coop_slot_class_t which);
/* True when `which` would be let through now, claiming nothing: for sends that may be skipped. */
bool coop_slots_free(const coop_slots_t *slots, coop_slot_class_t which);
void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which);
/* The link refused `which` for want of a message slot. */
void coop_slots_full(coop_slots_t *slots, coop_slot_class_t which);
/* RECORD or PIECE ended without contending for a slot (the session's own byte reserve, the
   baseline's ceiling, an error): no claim. */
void coop_slots_drop(coop_slots_t *slots, coop_slot_class_t which);
/* Called before the tick's own sends: a live claim not tried for two ticks in a row and for
   give_up_s is given up, since the game stopped asking for it. */
void coop_slots_end_tick(coop_slots_t *slots, double now_s);

#endif
