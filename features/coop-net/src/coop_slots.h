#ifndef FEATURES_COOP_NET_COOP_SLOTS_H
#define FEATURES_COOP_NET_COOP_SLOTS_H

#include <stdbool.h>
#include <stdint.h>

/* Who may take a path's next message slot: pure logic, one per path, no session or link. The
   caller asks before it tries the link and reports how the try ended; the order lives here alone
   (coop_slots.c). A refusal says nothing about whether a slot was free, since the link frees one
   only once the peer has read what came before, so only a transmission moves the order. */

typedef enum coop_slot_class {
    COOP_SLOT_SESSION = 0, /* the session's own messages waiting in an outbox */
    COOP_SLOT_STATE,       /* a state packet: the game's, or an empty one when a heartbeat is due */
    COOP_SLOT_RECORD,      /* a game record */
    COOP_SLOT_PIECE,       /* a baseline piece */
    COOP_SLOT_CLASSES,
} coop_slot_class_t;

enum { COOP_SLOT_RANKED = 3 }; /* STATE, RECORD, PIECE */

typedef struct coop_slots {
    coop_slot_class_t order[COOP_SLOT_RANKED]; /* front: transmitted longest ago */
    bool session_due;                          /* the outbox holds the session's own messages */
    bool beat_due;                             /* a heartbeat is due: the state waits */
    bool beat_overdue;                         /* past the handshake, the state last went two heartbeats ago */
    bool beat_jumped;                          /* the path's last transmission was an overdue state */
    bool here[COOP_SLOT_CLASSES];              /* asking in the caller's current call */
    bool claim[COOP_SLOT_CLASSES];             /* held back or refused, and not given up */
    bool tried_tick[COOP_SLOT_CLASSES];        /* tried since the last coop_slots_end_tick */
    uint32_t missed[COOP_SLOT_CLASSES];        /* ends of tick in a row a claim was not tried */
    double tried_s[COOP_SLOT_CLASSES];         /* the last end of tick it had been tried by */
    coop_slot_class_t holder;                  /* the turn holder seen at the last end of tick */
    double holder_s;                           /* when it was first seen holding the turn */
    uint32_t holder_ticks;                     /* ends of tick it has held the turn since */
    bool holder_past;                          /* it had reached the hold limit at the last end of tick */
    double now_s;                              /* the last end of tick */
    double give_up_s;                          /* a claim not tried for this long, and two ticks, is given up */
    double hold_s;                             /* a holder that has not transmitted for this long, and two ticks, passes */
} coop_slots_t;

void coop_slots_reset(coop_slots_t *slots, double give_up_s, double hold_s);
/* SESSION: the outbox is not empty. STATE: a heartbeat is due. The caller restates both before
   asking. */
void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due);
/* The handshake is done and the state last went two heartbeats ago: the state takes the next
   free slot ahead of the session's messages, the turn holder and the rank, so no number of
   waiting messages or holders silences the path past the timeout; not the slot right after one
   it took so. A state transmitted ends it.
   The caller restates it with the others. */
void coop_slots_overdue(coop_slots_t *slots, bool overdue);
/* STATE, RECORD or PIECE is asking now: stated on entry, before a due heartbeat is decided in the
   same call, so a class whose turn it is is not passed over by it. */
void coop_slots_want(coop_slots_t *slots, coop_slot_class_t which);
/* True when no class waits ahead of `which`. A class held back keeps a claim. */
bool coop_slots_ask(coop_slots_t *slots, coop_slot_class_t which);
/* As coop_slots_ask, claiming nothing: for sends that may be skipped. */
bool coop_slots_free(const coop_slots_t *slots, coop_slot_class_t which);
/* `which` transmitted: it goes to the back of the order. SESSION too, so an overdue state never
   goes ahead twice in a row. */
void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which);
/* The link refused `which`: it keeps its claim and its place. */
void coop_slots_full(coop_slots_t *slots, coop_slot_class_t which);
/* RECORD or PIECE ended without contending for a slot (the session's own byte reserve, the
   baseline's ceiling, an error): no claim. */
void coop_slots_drop(coop_slots_t *slots, coop_slot_class_t which);
/* Called before the tick's own sends. A claim not tried for two ticks and give_up_s is given up,
   since the game stopped asking for it. A turn holder that has not transmitted for two ticks and
   hold_s passes its turn here at the next end of tick, keeping its claim, whatever held it back
   (the link, the session's messages, the order), so no one class blocks the others for longer:
   the tick between gives a holder that asks every tick the slot that frees as it reaches the
   limit. */
void coop_slots_end_tick(coop_slots_t *slots, double now_s);

#endif
