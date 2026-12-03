#ifndef BODY_SYNC_SYNC_RECEIVER_H
#define BODY_SYNC_SYNC_RECEIVER_H

/* The naive receiver: the newest state per body, applied as the stub applies it (a kinematic
   copy driven to the newest pose, placed outright when far, new or at rest, held still without
   news). A playback buffer replaces it behind the same calls. Pure C: it keeps states and
   decides; the shell moves the Box3D body as the decision says. */

#include <stdbool.h>
#include <stdint.h>

#include "sync_codec.h"

#define SYNC_SNAP_DISTANCE 2.0f /* m: a copy farther than this from its pose jumps there */

typedef struct sync_received {
    bool has;
    bool fresh;    /* not applied yet */
    uint8_t from;  /* the sender: a new sender's ticks are not comparable with the old one's */
    uint32_t tick; /* the sender's, of the packet, or the owner's sample tick when relayed */
    bool ordered;  /* `tick` orders the sender's next records: one session of that seat */
    sync_record_t newest;
    /* A sim record's own; for a copy record, estimated from its pose and the one before it
       from the same sender, so a body taken over from a copy keeps moving. */
    float velocity[3];
    float angular[3];
    /* Rare groups are sticky: the last value of each group received stays until replaced. They
       are one timeline's (`rare_from`): the first record on another replaces them all, since a
       new owner's first record carries every group and the old owner's speak for nobody now.
       Only the current owner's timeline may come here: the caller refuses an older ownership's
       record, which arrival order alone would take for a new owner. Kept with no pose too, from
       a merge (sync_receiver_merge_rare). */
    uint8_t known;
    sync_rare_t rare;
    uint8_t rare_from;
    bool rare_ordered; /* `rare_tick` orders that timeline's next groups */
    /* The tick on `rare_from` of the newest record whose groups are kept: ahead of `tick` after
       a merge without the pose (sync_receiver_merge_rare). */
    uint32_t rare_tick;
    bool rare_merged; /* the last store or merge took its record's groups (an older record's are not) */
    /* `rare_tick` is a sample the clock refused: it orders the groups after it until the clock
       admits a sample past it, or lapses once SYNC_FAR_RUN admitted samples fell below it (the
       run a clock restart takes), so a lone far tick shuts the owner's groups out that long at
       most. */
    bool rare_unconfirmed;
    uint8_t rare_below;
} sync_received_t;

/* Host: the newest tick of a body's pose a seat had taken, the order its later records meet. It
   is that seat's own clock, which no ownership move restarts: it is not reset when the body
   moves, and only a pose the clock admitted and the store took moves it. */
typedef struct sync_declared {
    bool seen;
    uint32_t tick;
} sync_declared_t;

typedef struct sync_receiver {
    float dt;
    float max_speed;
    sync_received_t bodies[BODY_SYNC_BODIES_MAX];
    sync_declared_t declared[BODY_SYNC_SEATS_MAX][BODY_SYNC_BODIES_MAX];
} sync_receiver_t;

void sync_receiver_init(sync_receiver_t *r, uint32_t tick_hz, float max_speed);
void sync_receiver_forget(sync_receiver_t *r, uint16_t slot);
/* A seat joined or left. The tick order holds within one session of a seat: a seat that comes
   back counts its ticks anew. A join forgets every state received from that seat; a leave
   keeps them (the host continues that seat's bodies from them) but drops their order. What
   the seat declared starts over either way. */
void sync_receiver_forget_seat(sync_receiver_t *r, uint8_t seat, bool keep_states);

typedef enum sync_intake {
    SYNC_INTAKE_STALE = 0, /* older than a record of that seat already seen: nothing of it counts */
    SYNC_INTAKE_REJECTED,  /* that seat does not simulate the body under the number it declared */
    SYNC_INTAKE_TAKE,      /* store it */
} sync_intake_t;

/* Host: a guest's record of a body that `owner_seat` simulates under `owner_number`: taken when
   it is newer than the seat's pose order and stamped by the owner with the owner's number.
   Moves nothing: sync_receiver_host_ordered does, once the pose is taken. */
sync_intake_t sync_receiver_host_intake(const sync_receiver_t *r, uint8_t seat, uint32_t tick, const sync_record_t *record, uint8_t owner_seat,
                                        uint16_t owner_number);
void sync_receiver_host_ordered(sync_receiver_t *r, uint8_t seat, uint16_t slot, uint32_t tick);

/* One decoded record from `from` stamped `tick`. False (stale) when that sender's same or a
   newer tick already arrived for the body; nothing of a stale record is kept. */
bool sync_receiver_store(sync_receiver_t *r, uint8_t from, uint32_t tick, const sync_record_t *record);
/* Only the record's rare groups, for a body this side simulates while its claim waits or a
   record whose pose the clock refused: the sender counts every group a packet carried as known
   once the packet arrived and does not send it again unchanged, so a group dropped here would
   stay unknown. The stored pose stays, or none while none came. False (nothing kept) for a
   record not newer than the groups kept from its timeline; a record of another timeline
   replaces them. Groups order by their own sample tick, `admitted` by the clock or not (see
   rare_unconfirmed for how long a refused one holds). */
bool sync_receiver_merge_rare(sync_receiver_t *r, uint8_t from, uint32_t tick, const sync_record_t *record, bool admitted);

typedef enum sync_copy_move {
    SYNC_COPY_HOLD = 0, /* stop where it is */
    SYNC_COPY_DRIVE,    /* move to the pose over one step */
    SYNC_COPY_PLACE,    /* set the pose, velocities zero */
} sync_copy_move_t;

/* What the shell does with a copy at apply, from where it is now and whether it was placed
   since it became a copy. Consumes `fresh`; target is set for DRIVE and PLACE. */
sync_copy_move_t sync_receiver_decide(sync_receiver_t *r, uint16_t slot, const float now_position[3], const float now_rotation[4], bool placed,
                                      float target_position[3], float target_rotation[4]);

#endif
