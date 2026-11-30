#ifndef FEATURES_BODY_SYNC_BODY_SYNC_CUES_H
#define FEATURES_BODY_SYNC_BODY_SYNC_CUES_H

/* Ids of one-shot events: a hit, an impact, a break's sound and spark, and the player intents
   that cause them (a punch, a contact claim). State that must survive loss (knocked, broken,
   held) travels as state; a cue is only played. Every endpoint plays each cue at most once and,
   per origin, in the order its ticks run:

   - The endpoint where the event happens makes its id (body_sync_cues_make) and plays it at
     once, a guest's own included: a prediction the host's copy never repeats.
   - The id goes with the intent to the host and, when the host accepts it, the host plays it and
     sends the same id to every guest, the origin among them. A receiver asks body_sync_cues_take
     and plays only on PLAY: its own cue coming back is OWN, a copy or one older than the newest
     played from that origin is SEEN, bytes no honest peer sends are REFUSED.

   A cue rides a record lane that keeps order (coop-net's records): a cue older than one already
   played is never played late, so nothing plays out of its tick order, and on an ordered lane
   none is late. Pure data, no Box3D, no allocation: a caller embeds one body_sync_cues_t per
   endpoint and moves the ids on its own records. Nothing here is a wire format. */

#include <stdbool.h>
#include <stdint.h>

#include "features/body_sync/body_sync_types.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    /* Sequences one origin may be ahead of or behind the newest a receiver took from it, either
       way: [1, W] ahead plays, (-W, 0] behind is SEEN (and OWN for this endpoint's own), the rest
       of the 16-bit circle is REFUSED. An honest gap stays inside it: the cues an origin makes
       while one of its records is on its way, at most cues_per_tick x tick_hz x
       BODY_SYNC_CUE_LAG_MAX_S, which body_sync_cues_init sizes to W. A quarter of the circle each
       way keeps the refused half between them, so a forged or corrupt sequence is never read as
       newer, and leaves 27 cues a tick at 60 Hz (the stand's old prototype made about one). */
    BODY_SYNC_CUE_WINDOW = 16384,
    /* The longest an open session holds a record (net-link's path timeout, coop-net's stall
       close), seconds. */
    BODY_SYNC_CUE_LAG_MAX_S = 10,
};

/* The seat that made the cue and its own count of cues, never 0 (it skips 0 at the wrap). */
typedef struct body_sync_cue_id {
    uint8_t origin;
    uint16_t sequence;
} body_sync_cue_id_t;

typedef enum body_sync_cue_verdict {
    BODY_SYNC_CUE_PLAY = 0, /* new: play it now */
    BODY_SYNC_CUE_OWN,      /* this endpoint made it and played it then: an echo or the host's copy */
    BODY_SYNC_CUE_SEEN,     /* played already, or older than the newest played from its origin */
    BODY_SYNC_CUE_REFUSED,  /* no honest peer sends it: dropped, nothing changes */
} body_sync_cue_verdict_t;

typedef struct body_sync_cue_origin {
    bool any; /* a cue taken since the seat was last reset */
    uint16_t sequence;
    uint32_t tick;
} body_sync_cue_origin_t;

typedef struct body_sync_cues {
    uint8_t seat;
    uint8_t seats;
    uint32_t per_tick; /* cues one tick may make: W over the ticks of BODY_SYNC_CUE_LAG_MAX_S */
    uint32_t made_count; /* made in made_tick */
    body_sync_cue_origin_t made; /* this endpoint's own newest */
    body_sync_cue_origin_t heard[BODY_SYNC_SEATS_MAX];
} body_sync_cues_t;

/* False for a seat outside `seats`, `seats` outside 1..BODY_SYNC_SEATS_MAX or `tick_hz` outside
   1..1000 (the seam's range). */
bool body_sync_cues_init(body_sync_cues_t *cues, uint8_t seat, uint32_t seats, uint32_t tick_hz);

/* The id of a cue this endpoint makes at `tick`, its own tick of the event; the caller plays it
   now. False, no id and nothing played, when `tick` is before the last one made (one origin's
   ticks never run back) or this tick already made per_tick cues: a cue dropped, never doubled. */
bool body_sync_cues_make(body_sync_cues_t *cues, uint32_t tick, body_sync_cue_id_t *out);

/* A cue `id` at its origin's `tick`, as `from` handed it: on the host a guest speaks only for
   itself; on a guest only the host speaks, for any origin. REFUSED for any other sender, an
   origin outside the seats, sequence 0, a sequence outside the window, an own sequence this
   endpoint never made, or a newer sequence at an older tick. PLAY moves that origin's newest. */
body_sync_cue_verdict_t body_sync_cues_take(body_sync_cues_t *cues, uint8_t from, body_sync_cue_id_t id, uint32_t tick);

/* The seat joined again or left: its sequences count anew (coop-net's seat session), so what
   this endpoint took from it is forgotten. Its own seat is never reset. */
void body_sync_cues_reset(body_sync_cues_t *cues, uint8_t seat);

/* "play", "own", "seen", "refused"; "unknown" past the last. */
const char *body_sync_cue_verdict_name(body_sync_cue_verdict_t verdict);

#ifdef __cplusplus
}
#endif

#endif
