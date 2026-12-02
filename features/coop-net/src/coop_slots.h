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
    COOP_SLOT_HEARTBEAT,   /* an empty state packet due by the clock */
    COOP_SLOT_RECORD,      /* a game record */
    COOP_SLOT_PIECE,       /* a baseline piece */
    COOP_SLOT_STATE,       /* the game's state and idle heartbeats */
    COOP_SLOT_CLASSES,
} coop_slot_class_t;

/* A reliable class's claim on the next slot. LIVE: it lost a slot to another class, so the
   heartbeat and the state yield until a claim has had its turn. SPENT: the link refused it on two
   turns yielded to it in a row, which is backpressure, not contention: it holds back no one. A
   slot freed by yielding may reach the link only once the peer has read what was sent before
   it, so one refused yielded turn is not yet backpressure. */
typedef enum coop_slot_claim {
    COOP_SLOT_CLAIM_NONE = 0,
    COOP_SLOT_CLAIM_LIVE,
    COOP_SLOT_CLAIM_SPENT,
} coop_slot_claim_t;

typedef struct coop_slots {
    bool due[COOP_SLOT_CLASSES];          /* SESSION, HEARTBEAT: their condition holds */
    uint8_t claim[COOP_SLOT_CLASSES];     /* RECORD, PIECE: a coop_slot_claim_t */
    bool offered[COOP_SLOT_CLASSES];      /* RECORD, PIECE: yielded a turn nobody has taken yet */
    bool tried_tick[COOP_SLOT_CLASSES];   /* RECORD, PIECE: tried this tick */
    uint32_t missed[COOP_SLOT_CLASSES];   /* RECORD, PIECE: ticks in a row a live claim was not tried */
    uint8_t strikes[COOP_SLOT_CLASSES];   /* RECORD, PIECE: refused on yielded turns in a row */
    uint32_t tried[COOP_SLOT_CLASSES];    /* RECORD, PIECE: `taken` when the class last tried */
    bool yielded[COOP_SLOT_CLASSES];      /* HEARTBEAT, STATE: held back for a claim, not gone since */
    uint32_t yielded_at[COOP_SLOT_CLASSES]; /* HEARTBEAT, STATE: `claim_turns` when they yielded */
    uint32_t taken;                       /* slots taken on the path */
    uint32_t claim_turns;                 /* turns a claim had: a slot, spent, or dropped on its turn */
    coop_slot_class_t last_reliable;      /* RECORD or PIECE, whichever took a slot last */
    double tried_s[COOP_SLOT_CLASSES];    /* RECORD, PIECE: the end of the last tick the class tried */
    double give_up_s;                     /* a live claim not tried for this long, and two ticks, is given up */
} coop_slots_t;

void coop_slots_reset(coop_slots_t *slots, double give_up_s);
/* SESSION and HEARTBEAT wait while their condition holds (an outbox not empty, a heartbeat due);
   the caller restates it before asking. */
void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due);
/* RECORD or PIECE is asking this tick: stated on entry, before the heartbeat is arbitrated in
   the same call, so a claim kept across frames counts as asked for. */
void coop_slots_want(coop_slots_t *slots, coop_slot_class_t which);
/* True when `which` may try the link now. HEARTBEAT is false while not due. A heartbeat or a
   state held back for a claim offers that claim the turn; a reliable class held back keeps a
   live claim. */
bool coop_slots_ask(coop_slots_t *slots, coop_slot_class_t which);
void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which);
/* The link refused RECORD or PIECE for want of a message slot. */
void coop_slots_full(coop_slots_t *slots, coop_slot_class_t which);
/* RECORD or PIECE ended without contending for a slot (the session's own byte reserve, the
   baseline's ceiling, an error): no claim. */
void coop_slots_drop(coop_slots_t *slots, coop_slot_class_t which);
/* The tick is over: a live claim not tried for two ticks in a row and for give_up_s is given up,
   since the game stopped asking for it; until then it keeps the heartbeat and the state yielding. */
void coop_slots_end_tick(coop_slots_t *slots, double now_s);

#endif
