#ifndef FEATURES_BODY_SYNC_BODY_SYNC_COOP_H
#define FEATURES_BODY_SYNC_BODY_SYNC_COOP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "features/body_sync/body_sync.h"
#include "features/coop_net/coop_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The glue between a coop-net session and a body-sync seam, so a game writes neither: it opens
   the session over the game's link, makes the seam (a guest's at the host's WELCOME, with the
   seat, seats and tick rate the session gives), routes every event, lands a joiner's baseline
   and the host's spawn, unbind and character records in the game's world, paces the state, keeps
   the packet fates, and sends records in the order they were made. Physics, contact judging,
   collecting the step and the game's own records stay the game's.

   One tick, nothing calls back but the world callbacks inside poll:
     body_sync_coop_set_time; body_sync_coop_poll until false;
     when body_sync_coop_ready: body_sync_coop_apply, the game's actions (claims and releases
     through this adapter), on the host body_sync_coop_poll_claim and _answer, b3World_Step, the
     game's contact judging, body_sync_collect(seam, body_sync_coop_tick);
     body_sync_coop_end_tick.

   Records to a seat leave in the order they were made, the adapter's own and the game's alike,
   and one the session refuses (FULL) holds every later one to the next tick. */

typedef struct body_sync_coop body_sync_coop_t;

typedef struct body_sync_coop_config {
    /* The game's link, opened with coop_session_lanes; the adapter never destroys it. */
    net_link_t *link;
    bool host;
    /* Host: seats of the session, the host's included, 1..BODY_SYNC_SEATS_MAX. */
    uint32_t seats;
    /* The game's own content and record tables; the adapter folds in body_sync_coop_config_key. */
    uint64_t build_key;
    /* Guest: coop_session_config_t.player_key, the same on every join of this instance; zero
       keys the seat by the link identity alone. */
    uint64_t player_key;
    const void *world_key;
    uint32_t world_key_size;
    uint32_t tick;          /* the game's tick at the start */
    bool keep_seats;        /* host: coop_session_config_t.keep_seats */
    float silence_timeout_s; /* zero: coop's default */
    /* The seam's config but its seat and seats, which the adapter sets: the host's from `seats`,
       a guest's from the WELCOME, where the host's tick rate must equal tick_hz. */
    body_sync_config_t seam;
    /* Guest: where a baseline and a spawn land (body_sync_table_world_t). Host: `context` only. */
    body_sync_table_world_t world;
    /* Game records per seat waiting behind earlier ones; zero: 256. Bytes they may hold; zero:
       65536, never below two largest records. The adapter's own records have room beyond both. */
    uint32_t record_queue_max;
    uint32_t record_queue_bytes;
    /* Measurement, may be NULL: each record as it leaves for `seat`, the adapter's own (`seam`)
       or the game's, without the envelope byte. Called with world.context. */
    void (*record_sent)(void *context, uint8_t seat, bool seam, const uint8_t *data, uint32_t size);
    /* Development only: the link's fake network on this end's sends (net_link_set_fake). */
    net_link_fake_t fake;
} body_sync_coop_config_t;

/* The seam's config key (body_sync_config_key) with the version of the adapter's record
   envelope, so two builds that frame records differently are refused at the handshake. The
   adapter folds it into the session's build_key itself. */
uint64_t body_sync_coop_config_key(const body_sync_config_t *seam);

/* NULL with the reason in `why` when the config is out of range, the session or the host's seam
   refuses it, or memory is short. */
body_sync_coop_t *body_sync_coop_create(const body_sync_coop_config_t *config, char *why, size_t why_size);
/* Ends the session (a guest leaves, a host closes every guest) and frees the seam; the game's
   bodies stay as they are. */
void body_sync_coop_destroy(body_sync_coop_t *coop);

/* This side's own leave: a guest's session ends with LEFT, a host's closes every guest. The seam
   and its world stay readable until destroy; nothing more is polled or sent. */
void body_sync_coop_leave(body_sync_coop_t *coop);

/* The seam: NULL on a guest before its WELCOME. Read and drive it directly but for what this
   header wraps: never body_sync_receive_state, write_state, state_sent, resolve, seat_joined,
   seat_left, claim, release, poll_claim, answer or unbind, and bind only the host's scene bodies
   right after create. */
body_sync_t *body_sync_coop_seam(const body_sync_coop_t *coop);
/* The session, for what it tells (tick, seats, stats) and the host's seat rules (kick, set_open,
   free_seat): never poll or send through it. Readable after CLOSED; NULL after a leave or a close
   this side made. */
coop_session_t *body_sync_coop_session(const body_sync_coop_t *coop);
/* The session's tick: the one the seam's apply and collect take. */
uint32_t body_sync_coop_tick(const body_sync_coop_t *coop);
/* True once the world holds the host's: always on a host, on a guest from READY until it closes. */
bool body_sync_coop_ready(const body_sync_coop_t *coop);
/* Why the last thing refused was refused: a config, a baseline, a peer's record. */
const char *body_sync_coop_last_error(const body_sync_coop_t *coop);

/* ---- events ---- */

typedef enum body_sync_coop_event_type {
    /* Guest: seated in `seat`; the seam exists now, empty. Its world arrives with READY. `data`,
       `size`: the host's world key, so a guest that joined without one builds that world into
       config.seam.world before READY. */
    BODY_SYNC_COOP_EVENT_WELCOME = 1,
    /* Guest: the host's baseline is in the world (world callbacks done, every body bound). Until
       now no state, record or spawn reached the seam or the game: what came before is inside it. */
    BODY_SYNC_COOP_EVENT_READY,
    /* A player took `seat` (identity, player_key on the host). The seam knows; the host greets a
       guest with its baseline at this tick's end_tick, after the game's answer to this event
       (body_sync_coop_bind_character). */
    BODY_SYNC_COOP_EVENT_SEAT_JOINED,
    /* The player of `seat` is gone (reason, kept); its waiting records, claims and character are
       dropped. While the game reads this the seam still shows that seat's bodies as it left them;
       the next poll gives them to the host (body_sync_seat_left). */
    BODY_SYNC_COOP_EVENT_SEAT_LEFT,
    /* Guest: over (reason). A baseline or a host record that would not land closes with
       COOP_CLOSE_WORLD or COOP_CLOSE_FORMAT, body_sync_coop_last_error says why. */
    BODY_SYNC_COOP_EVENT_CLOSED,
    /* The game's record from `seat` at its `tick`: `data`, `size`, readable until the next poll. */
    BODY_SYNC_COOP_EVENT_RECORD,
    /* Guest: the host says `seat`'s character is `id` (BODY_SYNC_ID_NONE: none now). */
    BODY_SYNC_COOP_EVENT_CHARACTER,
    /* Guest: a body the host spawned is bound under `id` (world.spawn and world.bind done). */
    BODY_SYNC_COOP_EVENT_SPAWNED,
    /* Guest: the host unbound `id`; the seam forgot it and world.remove destroyed it. */
    BODY_SYNC_COOP_EVENT_UNBOUND,
} body_sync_coop_event_type_t;

typedef struct body_sync_coop_event {
    body_sync_coop_event_type_t type;
    uint8_t seat;
    uint64_t identity;
    uint64_t player_key;
    uint32_t reason;
    bool kept;
    uint32_t tick;
    body_sync_id_t id;
    const uint8_t *data;
    uint32_t size;
} body_sync_coop_event_t;

/* The session's clock, seconds, before polling (coop_session_set_time). */
void body_sync_coop_set_time(body_sync_coop_t *coop, double now_s);
/* The next event the game sees, or false. States go to the seam inside; one the seam refuses
   closes its sender with FORMAT, as does a host's record that does not land. */
bool body_sync_coop_poll(body_sync_coop_t *coop, body_sync_coop_event_t *out);
/* The game read its peer's record and refuses it: the host kicks that seat with `reason`; a guest
   leaves (the host reads LEFT) and its next poll reports CLOSED with `reason`. */
void body_sync_coop_refuse(body_sync_coop_t *coop, uint8_t seat, uint32_t reason);

/* ---- the tick ---- */

/* body_sync_apply at the session's tick, then the claim rule: a guest's grab (a claim held until
   release) made through body_sync_coop_claim that turned back into a copy while still
   unconfirmed (refused, or crossed by another move of the body) is claimed once more, with the
   holder and the kinematic type it had before the loss, so a held grab survives a crossing; a
   second loss stands. False on a guest before READY. */
bool body_sync_coop_apply(body_sync_coop_t *coop);

/* body_sync_claim and body_sync_release, tracking a guest's claim until the host confirms it,
   its release, its second loss or its unbind. A game that lets go of a grab whose claim is still
   unconfirmed calls release, also when the body turned into a copy: the adapter then forgets it. */
body_sync_result_t body_sync_coop_claim(body_sync_coop_t *coop, body_sync_id_t id, body_sync_hold_t hold);
body_sync_result_t body_sync_coop_release(body_sync_coop_t *coop, body_sync_id_t id);

/* Host: body_sync_poll_claim and body_sync_answer. A claim the game has not answered by
   end_tick, polled or not, gets the default there: granted when the host owns the body and
   nobody holds it, refused otherwise; counted in body_sync_coop_stats. Past 64 polled and
   unanswered, the oldest takes the default at once. */
bool body_sync_coop_poll_claim(body_sync_coop_t *coop, body_sync_claim_event_t *out);
body_sync_result_t body_sync_coop_answer(body_sync_coop_t *coop, const body_sync_claim_event_t *claim, bool granted);

/* Host: a body the game made in its world, bound (body_sync_bind) and told to every seated guest,
   who makes it from template `source` through world.spawn. A later joiner has it in its
   baseline, from the same template. */
body_sync_result_t body_sync_coop_spawn(body_sync_coop_t *coop, body_sync_id_t id, const body_sync_bind_t *bind, uint8_t source);
/* Host: body_sync_unbind, told to every seated guest; the game destroys its body after. */
body_sync_result_t body_sync_coop_unbind(body_sync_coop_t *coop, body_sync_id_t id);
/* Host: `id` is `seat`'s character: it moves to that seat (body_sync_assign, held until
   release) and every guest hears it; a later one hears every character as it stands at its
   baseline, first behind it. BODY_SYNC_ID_NONE clears it. */
body_sync_result_t body_sync_coop_bind_character(body_sync_coop_t *coop, uint8_t seat, body_sync_id_t id);
/* The character the host named for `seat`, BODY_SYNC_ID_NONE when none. */
body_sync_id_t body_sync_coop_character(const body_sync_coop_t *coop, uint8_t seat);

/* What a full queue may drop: a record a later one can stand in for (a cosmetic cue). */
enum { BODY_SYNC_COOP_SHEDDABLE = 1u << 0 };

typedef enum body_sync_coop_send_result {
    BODY_SYNC_COOP_QUEUED = 0,
    /* Queued; the queue was full and its oldest sheddable record gave way, never sent. */
    BODY_SYNC_COOP_QUEUED_SHED,
    BODY_SYNC_COOP_SHED,      /* a sheddable record finding the queue full: not queued */
    BODY_SYNC_COOP_FULL,      /* the queue is full of records that may not be dropped */
    BODY_SYNC_COOP_TOO_LARGE, /* over body_sync_coop_record_max */
    BODY_SYNC_COOP_NO_SEAT,   /* nobody sits there, a guest named another than the host, or not ready */
} body_sync_coop_send_result_t;

/* One game record to `seat`, sent at end_tick behind everything queued before it; it arrives
   once and in order, as a RECORD event. */
body_sync_coop_send_result_t body_sync_coop_send_record(body_sync_coop_t *coop, uint8_t seat, const void *data, uint32_t size, uint32_t flags);
/* The largest game record: the session's less the envelope byte. */
uint32_t body_sync_coop_record_max(const body_sync_coop_t *coop);

/* After the game's collect: greets the seats joined this tick with their baseline, sends every
   seat its state packets as the pace allows, reads the fates back into the seam, sends the
   queued records, answers claims left waiting, and ends the session's tick. */
void body_sync_coop_end_tick(body_sync_coop_t *coop);

/* ---- measurements ---- */

typedef struct body_sync_coop_seat_stats {
    uint64_t state_ticks_due;  /* end_ticks that had state for the seat */
    uint64_t state_ticks_sent; /* of them, those whose packets the session took */
    uint64_t records_sent;
    uint64_t record_bytes_sent; /* envelope included */
    uint32_t records_shed;
    uint32_t records_full;
    uint32_t records_queued; /* waiting now */
    uint32_t claims_defaulted; /* host: claims end_tick answered for the game */
    uint32_t ticks_over_packet; /* end_ticks whose state and records to the seat passed one state packet */
} body_sync_coop_seat_stats_t;

/* coop_session_stats with this adapter's pace written in (coop_pace_annotate): for an overlay. */
void body_sync_coop_session_stats(const body_sync_coop_t *coop, coop_session_stats_t *out);

/* False for a seat out of range. Counters start over when the seat is taken again. */
bool body_sync_coop_stats(const body_sync_coop_t *coop, uint8_t seat, body_sync_coop_seat_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif
