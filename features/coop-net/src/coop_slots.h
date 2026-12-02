#ifndef FEATURES_COOP_NET_COOP_SLOTS_H
#define FEATURES_COOP_NET_COOP_SLOTS_H

#include <stdbool.h>

/* Who may take a path's next message slot: pure logic, one per path, no session or link. The
   caller asks coop_slots_may before it tries the link and reports what the link answered; the
   order lives here alone (coop_slots.c). */

typedef enum coop_slot_class {
    COOP_SLOT_SESSION = 0, /* the session's own messages waiting in an outbox */
    COOP_SLOT_HEARTBEAT,   /* an empty state packet due by the clock */
    COOP_SLOT_RECORD,      /* a game record */
    COOP_SLOT_PIECE,       /* a baseline piece */
    COOP_SLOT_STATE,       /* the game's state and idle heartbeats */
    COOP_SLOT_CLASSES,
} coop_slot_class_t;

typedef struct coop_slots {
    bool waiting[COOP_SLOT_CLASSES];
    double since_s[COOP_SLOT_CLASSES]; /* the last refusal of a class that waits for being refused */
    coop_slot_class_t last;            /* the class that took the last slot */
    coop_slot_class_t last_reliable;   /* RECORD or PIECE, whichever took a slot last */
    double wait_s;                     /* a refusal not retried for this long is given up */
} coop_slots_t;

void coop_slots_reset(coop_slots_t *slots, double wait_s);
/* SESSION and HEARTBEAT wait while their condition holds (an outbox not empty, a heartbeat due);
   the caller states it before asking. */
void coop_slots_due(coop_slots_t *slots, coop_slot_class_t which, bool due);
/* True when `which` may try the link now. */
bool coop_slots_may(const coop_slots_t *slots, coop_slot_class_t which, double now_s);
/* True when `which` waits for a slot now. */
bool coop_slots_waiting(const coop_slots_t *slots, coop_slot_class_t which, double now_s);
void coop_slots_took(coop_slots_t *slots, coop_slot_class_t which);
/* The link or the caller's own room refused `which`, or coop_slots_may held it back: it keeps its
   claim on the next slot until it goes or gives up for wait_s. */
void coop_slots_refused(coop_slots_t *slots, coop_slot_class_t which, double now_s);

#endif
