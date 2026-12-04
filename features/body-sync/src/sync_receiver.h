#ifndef BODY_SYNC_SYNC_RECEIVER_H
#define BODY_SYNC_SYNC_RECEIVER_H

/* The newest state per body and the order it is taken in. Pure C: it keeps states; the
   playback buffer plays them and the shell moves the Box3D body.

   Order: one rule per body, sync_receiver_accept. The owner and its epoch name whose state it
   is; the tick is the sender's, the timeline the record plays on. A record of a newer epoch is
   taken whatever its tick (a new owner's ticks may lie anywhere), one of the same owner and
   epoch only when its tick is newer, and an older epoch never. Which epoch is current is the
   authority's word, judged before this. */

#include <stdbool.h>
#include <stdint.h>

#include "sync_codec.h"

typedef struct sync_received {
    bool has;      /* a pose came */
    bool block;    /* a block came: newest.rare holds it */
    bool ordered;  /* `owner`, `epoch` and `tick` order the next record: one session of its sender */
    uint8_t from;  /* the sender, whose session the order belongs to */
    uint8_t owner;
    uint16_t epoch;
    uint32_t tick; /* the sender's, of the packet */
    uint32_t pose_tick; /* the sender's, of the newest pose */
    /* The newest record: its pose and block; its data the newest that came, kept while later
       records carry none (newest.rare.has_data: any came). */
    sync_record_t newest;
    /* A sim record's own; for a copy record, estimated from its pose and the one before it
       of the same ownership, so a body taken over from a copy keeps moving. */
    float velocity[3];
    float angular[3];
} sync_received_t;

typedef struct sync_receiver {
    float dt;
    float max_speed;
    sync_received_t bodies[BODY_SYNC_BODIES_MAX];
} sync_receiver_t;

void sync_receiver_init(sync_receiver_t *r, uint32_t tick_hz, float max_speed);
void sync_receiver_forget(sync_receiver_t *r, uint16_t slot);
/* A seat joined or left. A sender's ticks order its records within one of its sessions: a join
   forgets every state received from that seat; a leave keeps them (the host continues that
   seat's bodies from them) but drops their order. */
void sync_receiver_forget_seat(sync_receiver_t *r, uint8_t seat, bool keep_states);

/* Whether a record of `slot` by `owner` at `epoch`, sent at `tick`, is newer than the kept one.
   Changes nothing. */
bool sync_receiver_accept(const sync_receiver_t *r, uint16_t slot, uint8_t owner, uint16_t epoch, uint32_t tick);

/* Keeps an accepted record from `from` sent at `tick`: its order, pose, velocities and block,
   and its data when it carries some. */
void sync_receiver_store(sync_receiver_t *r, uint8_t from, uint32_t tick, const sync_record_t *record);
/* Keeps only the order, the block and the data of an accepted record, for a body this side
   simulates while its claim waits: the pose stays, or none while none came; its velocities
   are zero, there being no pose at that tick to estimate them from. */
void sync_receiver_store_block(sync_receiver_t *r, uint8_t from, uint32_t tick, const sync_record_t *record);

#endif
