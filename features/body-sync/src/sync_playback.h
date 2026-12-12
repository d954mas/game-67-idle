#ifndef BODY_SYNC_SYNC_PLAYBACK_H
#define BODY_SYNC_SYNC_PLAYBACK_H

/* The playback receiver: one timeline per sender, a buffer of snapshots per body, and what
   each copy does this tick. Pure C: records and ticks in; per body a pose at playback time and
   how to move there out. The Box3D shell performs it and decides nothing.

   Timeline. A record plays on the timeline of the seat that sent it, in that sender's ticks: on
   a guest everything comes from the host, which sends its whole world on its own clock (a
   guest's body as the host plays it back), so a guest has one timeline; on the host each guest
   sends her own bodies on hers. A character, what it carries and what it threw play together.

   Clock, per timeline: one offset, o = sample tick - local tick of each arriving sample. A
   sample above the offset raises it at once (the fastest path so far); otherwise it sinks by
   SYNC_OFFSET_DECAY_TICKS a second, never below the latest sample's o. Target = local + offset
   - delay. An underrun forgets the offset: playback reached the newest sample while the target
   lies past it, so the path got slower (a latency rise, a sender's hitch, a silence) and the
   next sample sets the offset from where it is; pace SYNC_PACE_SLOW then rebuilds the delay
   in delay / (1 - SYNC_PACE_SLOW) ticks, a second, however much slower the path got.
   Each local tick playback += pace, pace = clamp(1 + (target - playback - 1) / 20,
   SYNC_PACE_SLOW, SYNC_PACE_FAST); then playback = min(playback, newest sample): it waits at
   the newest sample, never extrapolates. A new timeline starts at min(target, newest).
   Behind the target by more than the jump span it jumps forward to min(target, newest),
   reports the jump (the shell hands the move to the render offset) and drops every snapshot
   the jump passed but a body's newest: a path from before the jump is no picture of now.
   Invariant: playback never decreases, never exceeds the newest sample seen, and grows by at
   most SYNC_PACE_FAST per local tick except at a reported jump. Every time is counted from the
   timeline's base with wrap-aware differences, so the invariant holds across the 32-bit wrap
   of the owner's ticks. Every well-formed sample is filed: a forged far tick is a forged value,
   which the clock does not defend against.

   Buffer. Up to SYNC_PLAYBACK_SNAPSHOTS per body, by sample tick. A full buffer drops the oldest
   once the next one is at or before playback; otherwise it keeps its span and drops the inner
   snapshot whose neighbours lie closest (a longer delay plays on coarser snapshots, never on a
   cut path). At playback time t a body
   takes the snapshots around t: position by cubic Hermite when both carry velocities (sim
   records) kept inside the box of the two snapshots' positions, linearly otherwise;
   rotation by normalized lerp on the shorter arc; velocities (for copy records, which carry
   none, the line's between the two snapshots)
   linearly. Before its first snapshot it holds that one's pose; past its newest it holds that
   pose with that snapshot's velocities (for a dynamic hold; none once frozen); past it, waiting
   (the seam lets a flight go on its own motion), frozen once t is the freeze span past it, and is driven on when the
   next snapshot comes. A rest snapshot at or before t gives its pose exactly and stops it.
   The block (sync_codec.h), its owner and epoch are the newest played snapshot's; its data too
   when it carries some (the caller files every record with the data received so far, so no
   snapshot is the only one that carries a change and thinning loses none). A snapshot is played
   once playback reaches it, or when it is filed behind playback or evicted unplayed while newer
   than the block played. A snapshot behind playback is buffered when it is the body's newest
   (a new owner's first state after her character moved the timeline on), else only played. A
   body's first snapshot on another timeline forgets what played of the old one. */

#include <stdbool.h>
#include <stdint.h>

#include "sync_codec.h"

enum {
    SYNC_PLAYBACK_SNAPSHOTS = 16, /* past the delay at one snapshot a tick, room for jitter */
    SYNC_REBASE_TICKS = 1 << 20,
};
/* Spans in seconds, as jitter and hitches are: sync_playback_t holds them in its ticks. */
#define SYNC_PLAYBACK_DELAY_S 0.1 /* behind the fastest path */
#define SYNC_JUMP_S 1.0           /* further behind its target, playback jumps */
#define SYNC_FREEZE_S (8.0 / 60.0)
#define SYNC_PACE_SLOW 0.9
#define SYNC_PACE_FAST 1.25
#define SYNC_OFFSET_DECAY_TICKS 1.0 /* a second */

/* Seconds in whole ticks at tick_hz, at least 2: a span of one tick has no room for a late packet. */
static inline uint32_t sync_ticks_of(double seconds, uint32_t tick_hz) {
    uint32_t n = (uint32_t)(seconds * (double)tick_hz + 0.5);
    return n < 2u ? 2u : n;
}

/* The render offset's one law, whatever set it: each tick it closes a share of its length that is
   10 % at 60 Hz, 1 - e^(-SYNC_OFFSET_RATE dt), never less than SYNC_OFFSET_SPEED_MIN dt (2 cm at
   60 Hz), a smaller remainder closing whole, and never more than SYNC_OFFSET_SPEED_MAX dt (5 cm at
   60 Hz) plus the share of what lies past SYNC_OFFSET_CAP_REACH_M. The cap equals the share's
   5 cm at 0.5 m and holds to 1 m, where its growth takes over from that same 5 cm, so the step
   grows with the length, never in a jump: an offset up to 1 m steps at most 5 cm a tick, one of
   L past it 5 cm plus a tenth of L - 1 m. Its turn closes by the share, never less than
   SYNC_OFFSET_SPIN_MIN dt (4 degrees at 60 Hz: the layer's dead zone pairs 1 cm with 2). At 60 Hz
   1 m closes in 29 ticks, 2 m in 39 and 5 m in 50: a copy arrives slower rather than jumps. Past
   SYNC_OFFSET_SNAP_M it is cleared and the copy is seen to jump: a glide of more is no longer read
   as one body moving (two simulations of one contested body part by up to 3.1 m in the random
   three-participant sweep). */
#define SYNC_OFFSET_RATE 6.3216f      /* 1/s: e^(-6.3216 / 60) = 0.9 */
#define SYNC_OFFSET_SPEED_MIN 1.2f    /* m/s */
#define SYNC_OFFSET_SPEED_MAX 3.0f    /* m/s, up to SYNC_OFFSET_CAP_REACH_M */
#define SYNC_OFFSET_CAP_REACH_M 1.0f
#define SYNC_OFFSET_SPIN_MIN 4.1888f  /* rad/s */
#define SYNC_OFFSET_SNAP_MM 5000 /* in millimetres, which the stand checks it against */
#define SYNC_OFFSET_SNAP_M (SYNC_OFFSET_SNAP_MM / 1000.0f)

/* A dynamic copy's velocity: the owner's plus the error closed over SYNC_CORRECT_TICKS, the
   correction no faster than SYNC_CORRECT_SPEED (m/s) and SYNC_CORRECT_SPIN (rad/s). */
#define SYNC_CORRECT_TICKS 3.0f
#define SYNC_CORRECT_SPEED 5.0f
/* An error past this a dynamic copy is placed at rather than driven to: closing it at
   SYNC_CORRECT_SPEED would show the copy running 5 m/s past its owner for 0.4 s and more, where the
   render offset glides it. */
#define SYNC_CORRECT_PLACE_M 2.0f
#define SYNC_CORRECT_SPIN 10.0f

typedef struct sync_snapshot {
    uint32_t tick; /* sample tick in its timeline */
    bool sim;
    bool at_rest;
    uint8_t owner;
    uint16_t epoch;
    float position[3];
    float rotation[4];
    float velocity[3];
    float angular[3];
    sync_rare_t rare; /* its block, and its data when it carried some */
    bool played;
} sync_snapshot_t;

typedef struct sync_timeline {
    bool active;
    bool started;
    bool timed;          /* `offset` holds: a sample came since the last underrun */
    uint32_t base;       /* a sample tick every time of the timeline is counted from */
    uint32_t local_base; /* the local tick `offset` counts local ticks from */
    double playback;     /* sample ticks after `base` */
    double offset;       /* sample - local, both counted from their bases */
    double latest;       /* the latest sample's sample - local: the offset's floor */
    float pace;
    uint32_t newest;
    uint32_t jumped_at; /* local tick of the last jump, + 1 (0: never) */
    uint32_t jumps;
} sync_timeline_t;

typedef struct sync_buffered {
    bool has;
    uint8_t timeline;
    uint8_t count;
    sync_snapshot_t snapshots[SYNC_PLAYBACK_SNAPSHOTS]; /* oldest first */
    bool played;      /* a snapshot played: `rare`, `owner` and `epoch` hold */
    uint8_t owner;    /* the played snapshot's ownership */
    uint16_t epoch;
    sync_rare_t rare; /* the block at playback time; rare.has_data: data played */
    uint32_t block_tick;
    bool ended; /* its owner changed (sync_playback_end): past its newest snapshot it holds still */
} sync_buffered_t;

typedef struct sync_playback {
    float dt; /* seconds a sample tick lasts at its sender: the Hermite tangents' scale */
    float max_speed; /* m/s, body_sync_config_t.max_speed: the most a copy record's line plays */
    uint32_t tick_hz;
    uint32_t delay, jump, freeze; /* ticks: SYNC_PLAYBACK_DELAY_S, SYNC_JUMP_S, SYNC_FREEZE_S */
    uint32_t local_tick;
    sync_timeline_t timelines[BODY_SYNC_SEATS_MAX];
    sync_buffered_t bodies[BODY_SYNC_BODIES_MAX];
} sync_playback_t;

void sync_playback_init(sync_playback_t *p, uint32_t tick_hz, float max_speed);
void sync_playback_forget_body(sync_playback_t *p, uint16_t slot);
/* The newest snapshot tick a body holds; false when none. */
bool sync_playback_newest(const sync_playback_t *p, uint16_t slot, uint32_t *tick);
/* The body's owner changed and the snapshots are the old owner's: it plays on to the first one
   after its playback time, drops the rest (a path its new owner never saw) and holds there with no
   motion, frozen, until a snapshot is filed again. */
void sync_playback_end(sync_playback_t *p, uint16_t slot);
/* Drops a body's snapshots at or before `tick` (what played stays). */
void sync_playback_forget_until(sync_playback_t *p, uint16_t slot, uint32_t tick);
/* A join forgets that seat's timeline and every snapshot on it; a leave forgets the timeline
   (its clock starts over) and keeps the snapshots. */
void sync_playback_forget_seat(sync_playback_t *p, uint8_t seat, bool keep_states);

typedef enum sync_file {
    SYNC_FILE_TAKEN = 0,
    SYNC_FILE_DUPLICATE, /* that body already holds this sample tick */
    SYNC_FILE_LATE,      /* behind playback and older than the newest buffered: only played, if
                            newer than what played */
} sync_file_t;

/* A sample's arrival on a timeline, before its record is filed; a repeated one is harmless. */
void sync_playback_arrival(sync_playback_t *p, uint8_t timeline, uint32_t sample_tick, uint32_t local_tick);
sync_file_t sync_playback_file(sync_playback_t *p, uint8_t timeline, uint32_t sample_tick, const sync_record_t *record);

/* Once per local tick, before apply: timelines move and snapshots they reach play. */
void sync_playback_advance(sync_playback_t *p, uint32_t local_tick);

typedef struct sync_play {
    bool known;
    float position[3];
    float rotation[4];
    float velocity[3];
    float angular[3];
    bool at_rest;
    bool frozen;
    bool waiting; /* at or past its newest snapshot, not frozen: no later one to play toward yet */
    bool past;    /* waiting with playback past that snapshot: its timeline went on without it */
    bool jumped;  /* its timeline jumped this tick */
} sync_play_t;

void sync_playback_sample(const sync_playback_t *p, uint16_t slot, sync_play_t *out);
/* The block and data as of playback time when the snapshot that played them is this owner's at
   `from` or a newer epoch (one ownership: its grant onward); NULL while nothing of it played. */
const sync_rare_t *sync_playback_rare(const sync_playback_t *p, uint16_t slot, uint8_t owner, uint16_t from);
/* The block and data last played, of whatever ownership; NULL while nothing played. */
const sync_rare_t *sync_playback_last_rare(const sync_playback_t *p, uint16_t slot);
/* Forgets what played of a body, its snapshots kept: one this side simulates holds its own
   block, and a block played before that is no word on it once it is a copy again. */
void sync_playback_forget_played(sync_playback_t *p, uint16_t slot);
/* The owner tick the slot plays; false while it has nothing to play (sync_play_t.known): a
   timeline's tick is no picture of a body whose snapshots were all dropped. */
bool sync_playback_tick(const sync_playback_t *p, uint16_t slot, double *owner_tick);
/* The owner tick `seat`'s timeline plays now, whatever bodies it carries; false before it starts. */
bool sync_playback_seat_tick(const sync_playback_t *p, uint8_t seat, double *owner_tick);

/* The rotation taking `from` to `to` on the shorter arc, as world axis times angle (radians). */
void sync_turn_between(const float from[4], const float to[4], float out[3]);

/* A kinematic copy: false when reaching the pose in one step needs more than max_speed or
   max_spin; the shell then places it there and hands the jump to the render offset. */
bool sync_drive_reachable(const float now_position[3], const float now_rotation[4], const sync_play_t *play, float dt, float max_speed,
                          float max_spin);
/* A dynamic copy's rotation on its locked angular axes (bits x y z), which a spin cannot turn:
   the part of the turn to `target` about those world axes, applied to `now`. False when that
   part is under SYNC_FACING_SET_RAD (setting a pose resets its contacts, so it is not done for
   a hair); the free axes are left to the spin. */
#define SYNC_FACING_SET_RAD 0.00872665f /* half a degree */
bool sync_drive_locked_turn(const float now[4], const float target[4], uint8_t locked_axes, float out[4]);

/* A dynamic copy's velocities for this step: the owner's plus the bounded correction. An owner
   standing still (its velocities under these) whose pose is within SYNC_CORRECT_REST_M and
   SYNC_CORRECT_REST_RAD gets zero: a correction of a hair it cannot close (pressed by what it
   stands among) would set a velocity every tick, and any velocity set wakes the island, so the
   bodies around it would never sleep. */
#define SYNC_CORRECT_REST_M 0.001f
#define SYNC_CORRECT_REST_RAD 0.0035f
#define SYNC_CORRECT_STILL_SPEED 0.001f
#define SYNC_CORRECT_STILL_SPIN 0.002f
void sync_drive_dynamic(const float now_position[3], const float now_rotation[4], const sync_play_t *play, float dt, float velocity[3],
                        float angular[3]);

typedef struct sync_offset {
    float position[3];
    float rotation[4];
} sync_offset_t;

void sync_offset_clear(sync_offset_t *o);
/* The physics pose jumped from `before` to `after`: the offset takes the difference so the drawn
   pose stays; past SYNC_OFFSET_SNAP_M it is cleared and the copy is seen to jump. */
void sync_offset_absorb(sync_offset_t *o, const float before_position[3], const float before_rotation[4], const float after_position[3],
                        const float after_rotation[4]);
/* Once per local tick of `dt` seconds. Physics never sees the offset; body_sync_render_offset
   reports it. */
void sync_offset_decay(sync_offset_t *o, float dt);
/* The drawn pose of a body at physics pose (p, q): drawn = offset + physics, its rotation the
   offset's turn times the physics rotation, normalized. */
void sync_offset_drawn(const sync_offset_t *o, const float p[3], const float q[4], float drawn[3], float turned[4]);
bool sync_offset_is_none(const sync_offset_t *o);

/* A copy's pose within these of its owner's is the owner's: above a copy record's 1/512 m grid and
   a 15-bit rotation, so a snapshot's rounding never moves a body. */
#define SYNC_COPY_DEAD_M 0.01f
#define SYNC_COPY_DEAD_RAD 0.035f
/* How far apart two copy records of one still pose may decode: each axis may round a grid step
   either way (a cell's diagonal, sqrt(3)/512 m). */
#define SYNC_COPY_GRID_M 0.0034f
/* A body its owner moves this fast is in flight there. Above a walk and a push, below a throw. */
#define SYNC_FLIGHT_SPEED 4.0f
/* The longest a copy's placement waits on a body this side simulates: a pose inside it for longer
   is no picture of its own push a loop late but where the owner holds the body. */
#define SYNC_PLACE_WAIT_TICKS 60u

#endif
