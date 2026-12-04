#ifndef BODY_SYNC_SYNC_AUTHORITY_H
#define BODY_SYNC_SYNC_AUTHORITY_H

/* Who simulates each body, carried in the state stream: every record names its owner and epoch,
   a guest's also its intent (sync_intent_t). Pure C, no Box3D: the shell asks it and reports what
   it received; it never touches a body.

   The host keeps per body (owner, epoch, granted): every move it makes grows the epoch, and it
   takes the owner's states stamped granted..epoch, so a verdict on another seat's claim never
   strands the carrier. A guest claims by stamping (self, epoch + 1, CLAIM) on every record until
   a host state answers; it releases by stamping (self, one past its newest epoch, RELEASE) with
   its final state until the host's state reaches that epoch. The host's verdict on a claim at an
   epoch past its own moves to that epoch: granted to the claimant, refused to the owner it has.
   A claimant that lets go before her claim was confirmed stamps CANCEL instead: her pose ends the
   ownership, her block, a claimant's, does not.
   A guest yields to any host state at or past the epoch it stamps that names another owner; one
   that names it confirms its claim, or renumbers the ownership its release ends, which then goes
   again past it; an older one is late. Epochs compare on the 16-bit circle.
   After every move the host sends a guest owner her own body (the epoch notice: its block counts,
   its pose not) until it hears her stamp that epoch with no intent.

   A body that becomes local continues the last owner's: its flags, hold, data and base from the
   newest block received, its motion type, locks and velocities at the shell's next apply, which
   `resume` asks for. A claimant's records carry no word on the block: on its grant it takes the
   notice's block but for what it changed itself since its claim (the flags bit by bit, the
   holder, the base type, the locks and the data, each apart). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "features/body_sync/body_sync_types.h"
#include "sync_codec.h"
#include "sync_policy.h"

typedef struct sync_authority_body {
    bool bound;
    uint16_t generation;
    uint8_t seat;     /* the owner; on a guest the host's word as last heard */
    uint16_t number;  /* the epoch; on a guest the newest heard */
    uint16_t granted; /* host: the epoch the owner's ownership began; her records count from it */
    bool notice;      /* host: a guest owner not yet heard at `number`, who is sent her own body */
    uint8_t intent;   /* guest: sync_intent_t of its records, NONE but while a claim or release waits */
    uint16_t stamp;   /* guest: the epoch its records carry while the intent waits */
    uint8_t hold;
    body_sync_id_t holder;
    body_sync_id_t last_holder; /* a settled hold ignores contacts with the character that let it go */
    uint8_t flags;
    bool holder_mine; /* the caller set the holder since this endpoint became local */
    bool resume;      /* became local: the shell continues it from the newest state at apply */
    /* The newest block received for the body, as far as authority reads it. */
    bool has_in;
    uint8_t in_hold;
    body_sync_id_t in_holder;
    uint8_t in_flags;
    /* Motion type and locks: a local body's as the shell read them at collect, a copy's as
       received; what a record of this side carries. */
    bool kinematic;
    uint8_t locks;
    /* The type the body takes while nobody holds it, apart as flags are: this endpoint's own
       (the bind's, a notice's, what it set: sync_authority_set_base_motion), and the owner's as
       last received, which a copy reads and a claim starts from. */
    bool base_kinematic;
    bool in_base_kinematic;
    bool base_mine; /* the owner set it since this endpoint became local */
    /* A notice's locks to continue from at the next resume. */
    bool take_motion;
    uint8_t take_locks;
    /* What the shell set at the last resume, to tell the owner's own changes since. */
    bool applied_valid;
    uint8_t applied_locks;
    uint8_t flags_mine; /* the flag bits set_flags changed since this endpoint became local */
    uint8_t data_size;
    uint8_t data[BODY_SYNC_DATA_MAX];
    uint8_t in_data_size;
    uint8_t in_data[BODY_SYNC_DATA_MAX];
    bool data_mine;
    bool locks_mine; /* the owner changed the locks since the last resume */
} sync_authority_body_t;

/* Host: a guest's claim waiting for the game's answer. A release from a seat that does not own
   the body is a claim too, whose grant takes its final state and hands the body to the host. */
typedef struct sync_authority_pending {
    bool active;
    bool polled;
    bool release;
    uint16_t epoch;
    uint8_t hold;
    uint32_t tick;
    uint32_t order;
    sync_record_t final; /* release: the claimant's state to go on from */
} sync_authority_pending_t;

/* Host: a guest's ownership of a body that ended, the epochs it held and when. */
typedef struct sync_authority_ended {
    bool valid;
    uint16_t from, to;
    uint32_t tick;
} sync_authority_ended_t;

typedef struct sync_authority {
    uint8_t self;
    uint8_t seats;
    bool joined[BODY_SYNC_SEATS_MAX];
    sync_authority_body_t bodies[BODY_SYNC_BODIES_MAX];
    sync_authority_pending_t pending[BODY_SYNC_SEATS_MAX][BODY_SYNC_BODIES_MAX];
    uint32_t pending_count, order;
    uint32_t holders_refused; /* guest: carriers refused when a body stopped being local, counted as stale */
    uint32_t now;
    /* Host: each seat's newest ended ownership of each body, kept through a leave until the
       body is bound again or the seat joins after one. */
    sync_authority_ended_t ended[BODY_SYNC_SEATS_MAX][BODY_SYNC_BODIES_MAX];
    /* Host: per slot and generation modulo 16, `now` at its last unbind (a bit in unbound_ever
       once there was one); bind refuses that generation modulo 16 for rebind_ticks after it
       (sync_policy_rebind_ticks), set by the shell, and no other. */
    uint32_t unbound_tick[BODY_SYNC_BODIES_MAX][16];
    uint16_t unbound_ever[BODY_SYNC_BODIES_MAX];
    uint32_t rebind_ticks;
    char *error; /* the shell's last-error text, written on INVALID */
    size_t error_size;
} sync_authority_t;

void sync_authority_init(sync_authority_t *a, uint8_t self, uint8_t seats, char *error, size_t error_size);
bool sync_authority_is_host(const sync_authority_t *a);

/* Joining forgets the seat's claims; a join after a leave (not a repeated one) also forgets its
   ended ownerships. Leaving forgets its claims too, and on the host every body of that seat moves
   to the host with its received hold and holder. */
void sync_authority_seat_joined(sync_authority_t *a, uint8_t seat);
void sync_authority_seat_left(sync_authority_t *a, uint8_t seat);

/* The shell has checked the id and the body; TAKEN when the slot holds a body, and on the host
   while it quarantines a generation equal modulo 16 that it unbound there. */
body_sync_result_t sync_authority_bind(sync_authority_t *a, body_sync_id_t id, uint8_t seat, uint16_t number);
/* Every other body that names it as its holder lets go: `freed` (when not NULL) gets a bit for
   each such body that is local here, whose motion the shell then sets by the rule. */
enum { SYNC_AUTHORITY_SLOT_WORDS = BODY_SYNC_BODIES_MAX / 64 };
body_sync_result_t sync_authority_unbind(sync_authority_t *a, body_sync_id_t id, uint64_t freed[SYNC_AUTHORITY_SLOT_WORDS]);

/* NULL when nothing is bound under `id` (slot, generation). */
sync_authority_body_t *sync_authority_body(sync_authority_t *a, body_sync_id_t id);
const sync_authority_body_t *sync_authority_body_const(const sync_authority_t *a, body_sync_id_t id);
/* This side simulates it: it owns it, or a claim or release of it waits. */
bool sync_authority_local(const sync_authority_t *a, const sync_authority_body_t *b);
/* Fills bound, local and owned of a census; the jumps are the implementation's. */
void sync_authority_census(const sync_authority_t *a, body_sync_census_t *out);
/* Hold and holder are the owner's: the received ones for a copy. */
void sync_authority_describe(const sync_authority_t *a, const sync_authority_body_t *b, body_sync_authority_t *out);
/* Whether `holder` may hold `id`: BODY_SYNC_ID_NONE, or a bound body other than `id` whose own
   chain of holders never comes back to `id`. A received holder that may not reads as none. */
bool sync_authority_holder_ok(const sync_authority_t *a, body_sync_id_t id, body_sync_id_t holder);

/* The body_sync.h calls of the same names, with the same results. */
body_sync_result_t sync_authority_claim(sync_authority_t *a, body_sync_id_t id, body_sync_hold_t hold);
body_sync_result_t sync_authority_release(sync_authority_t *a, body_sync_id_t id);
bool sync_authority_poll(sync_authority_t *a, body_sync_claim_event_t *out);
/* A granted release (sync_authority_pending_t) sets *commit to the final state the host goes
   on from, valid until the next intake; NULL otherwise. */
body_sync_result_t sync_authority_answer(sync_authority_t *a, const body_sync_claim_event_t *claim, bool granted, const sync_record_t **commit);
body_sync_result_t sync_authority_assign(sync_authority_t *a, body_sync_id_t id, uint8_t seat, body_sync_hold_t hold);
body_sync_result_t sync_authority_set_holder(sync_authority_t *a, body_sync_id_t id, body_sync_id_t holder);
body_sync_result_t sync_authority_set_flags(sync_authority_t *a, body_sync_id_t id, uint8_t flags);
body_sync_result_t sync_authority_set_data(sync_authority_t *a, body_sync_id_t id, const void *data, uint32_t size);

/* What a record of a local body says of its ownership: owner, epoch and intent. */
void sync_authority_stamp(const sync_authority_t *a, const sync_authority_body_t *b, uint8_t *owner, uint16_t *epoch, uint8_t *intent);
/* The body goes out every tick: a guest's claim or release waits, or the host owes its owner the
   notice. */
bool sync_authority_urgent(const sync_authority_t *a, const sync_authority_body_t *b);

/* Guest: a host state of the body names `owner` at `epoch`. */
typedef enum sync_state_order {
    SYNC_ORDER_LATE = 0,  /* older than the ownership this side holds or stamps: dropped */
    SYNC_ORDER_COPY,      /* a copy's state, to play */
    SYNC_ORDER_LOCAL,     /* the body is local here and stays so (a release re-stamped past it); the state's pose is not its own */
    SYNC_ORDER_GRANTED,   /* local from now on: its claim was granted, sync_authority_adopt keeping its own */
    SYNC_ORDER_ASSIGNED,  /* local from now on by the host's move: sync_authority_adopt, whole */
} sync_state_order_t;
sync_state_order_t sync_authority_guest_order(sync_authority_t *a, sync_authority_body_t *b, uint8_t owner, uint16_t epoch);
/* A notice's block (`holder` as this side names it) becomes the body's, but for what this side
   changed since its claim when `keep_own`. */
void sync_authority_adopt(sync_authority_t *a, sync_authority_body_t *b, const sync_rare_t *block, body_sync_id_t holder, bool keep_own);

/* Host: a guest's record of the body. */
typedef enum sync_intake {
    SYNC_INTAKE_REJECT = 0, /* nothing of it counts */
    SYNC_INTAKE_STATE,      /* the owner's state, pose and block */
    SYNC_INTAKE_POSE,       /* the owner's pose; its block is a claimant's, the host keeps its own */
    SYNC_INTAKE_RELEASED,   /* the owner's final state: the body is the host's from it */
    SYNC_INTAKE_CLAIM,      /* a claim waits for the game (sync_authority_poll) */
} sync_intake_t;
sync_intake_t sync_authority_intake(sync_authority_t *a, sync_authority_body_t *b, uint8_t seat, uint32_t tick, const sync_record_t *record);

/* The shell stored a newer block of the body. A holder that is no bound body here, or closes a
   loop in this endpoint's view, is an ordering effect (the holder's own bind or state still on its
   way) and reads as none: false then, for the shell to count as stale. */
bool sync_authority_received(sync_authority_t *a, sync_authority_body_t *b, uint8_t hold, body_sync_id_t holder, uint8_t flags);
void sync_authority_received_data(sync_authority_body_t *b, uint8_t size, const uint8_t *data);
/* A copy's motion as received (known false: never received). */
void sync_authority_received_motion(sync_authority_body_t *b, bool known, bool kinematic, uint8_t locks);
void sync_authority_received_base(sync_authority_body_t *b, bool base_kinematic);
/* The base type as this endpoint reads it: its own for a local body, the owner's for a copy. */
bool sync_authority_base(const sync_authority_t *a, const sync_authority_body_t *b);
/* The block as this side has it: its own for a local body or none received, else the newest
   received. On the host, a guest's body's block as the host holds it, which the notice carries. */
uint8_t sync_authority_flags(const sync_authority_t *a, body_sync_id_t id);
uint32_t sync_authority_data(const sync_authority_t *a, body_sync_id_t id, void *out, uint32_t capacity);
void sync_authority_block(const sync_authority_t *a, const sync_authority_body_t *b, sync_rare_t *out);

/* A local body's motion as the shell read it at collect. */
void sync_authority_note_motion(sync_authority_t *a, sync_authority_body_t *b, bool kinematic, uint8_t locks);
/* The motion type of a body this endpoint gains or keeps authority over, on every path: held,
   kinematic, its holder drives it; else its base type. The current type received is never
   adopted: a held body goes out kinematic, and a new owner without its holder would keep it
   kinematic with nothing to move it. */
bool sync_authority_resume_kinematic(const sync_authority_body_t *b);
/* Local only: the type the body takes while nobody holds it, replicated with its motion. */
body_sync_result_t sync_authority_set_base_motion(sync_authority_t *a, body_sync_id_t id, bool kinematic);
/* After sync_authority_bind: the hold, holder, flags and base type the body starts with (a late
   joiner's table carries the host's). */
void sync_authority_bound_as(sync_authority_t *a, sync_authority_body_t *b, uint8_t hold, body_sync_id_t holder, uint8_t flags, bool base_kinematic);
/* The locks a resume continues from: a notice's, else the state received, else the bind's. */
uint8_t sync_authority_resume_locks(const sync_authority_body_t *b, bool received_known, uint8_t received_locks, uint8_t bound_locks);
/* The shell set this motion at a resume. */
void sync_authority_applied(sync_authority_body_t *b, bool kinematic, uint8_t locks);

/* The seats a body's state goes to this tick (bit per seat): a guest sends what it simulates
   to the host; the host sends each joined guest every body that guest does not own, and the
   owner her own while the notice is owed. */
uint8_t sync_authority_route(const sync_authority_t *a, uint32_t slot);
/* How a copy is held here: on the host a body a guest simulates stays dynamic with its own
   mass, its velocity corrected toward the guest's state, so it pushes light bodies and is held
   by heavy ones; unless the owner holds it kinematic (carried), and everywhere else, a copy is
   kinematic and driven to its playback pose. */
bool sync_authority_holds_dynamic(const sync_authority_t *a, const sync_authority_body_t *b, bool owner_kinematic);

/* The hold of a copy here: CORRECTED as holds_dynamic says, DRIVEN otherwise. */
typedef enum sync_hold_kind {
    SYNC_HOLD_DRIVEN = 0, /* kinematic, driven to the playback pose (sync_drive_reachable) */
    SYNC_HOLD_CORRECTED,  /* dynamic, the owner's velocity plus a bounded correction (sync_drive_dynamic) */
} sync_hold_kind_t;
sync_hold_kind_t sync_authority_hold_kind(const sync_authority_t *a, const sync_authority_body_t *b, bool owner_kinematic);

/* Whether this side's packets carry moving bodies as sim records: a guest's do, since the host
   may take any of them back at any tick; the host's go to guests as copies. */
bool sync_authority_sends_sim(const sync_authority_t *a);

/* A local body with a settled hold, after the step: asleep, or touched a moving body other
   than its last holder. The policy decides (sync_policy_flight_returns): true when the hold
   ended: the host keeps the body with no hold, a guest releases it. */
bool sync_authority_settle(sync_authority_t *a, body_sync_id_t id, bool asleep, bool touched_moving, uint32_t age);

/* Host: whether `seat` may report a contact of `agent` under `epoch` (body_sync_check_contact):
   every argument untrusted, anything unknown STALE. An ended ownership counts for `grace_ticks`
   of `now` after its end. */
body_sync_contact_verdict_t sync_authority_check_contact(const sync_authority_t *a, uint8_t seat, body_sync_id_t agent, uint16_t epoch,
                                                         uint32_t grace_ticks);
/* The epoch a contact report of a local body names (body_sync_contact_epoch): false while its
   claim waits. */
bool sync_authority_contact_epoch(const sync_authority_t *a, const sync_authority_body_t *b, uint16_t *epoch);

/* The id a record's holder names on this side, by slot and low generation bits; NONE when no
   body of that generation is bound there. */
body_sync_id_t sync_authority_holder_id(const sync_authority_t *a, uint32_t slot, uint8_t generation_low, uint8_t generation_bits);

#endif
