#ifndef FEATURES_BODY_SYNC_BODY_SYNC_H
#define FEATURES_BODY_SYNC_BODY_SYNC_H

#include <stdbool.h>
#include <stdint.h>

#include "box3d/box3d.h"
#include "features/body_sync/body_sync_table.h"
#include "features/body_sync/body_sync_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The sync seam: one endpoint's Box3D bodies written to bytes and applied from bytes. It knows
   no transport, session, game or stand: the caller moves the bytes (coop-net in practice) and
   decides what may be grabbed and who wins a dispute.

   One body_sync_t per endpoint world. The caller owns the loop and calls, each tick, in this
   order: body_sync_receive_state for what arrived, body_sync_apply, its own actions, b3World_Step,
   its own judging of the step's contacts (impacts of the bodies it simulates), body_sync_collect
   (which may end settled holds, so contacts are judged before it), then for each seat
   body_sync_write_state until it returns false, then the session's flush. Everything the seam
   says travels in its state packets, ownership included: it has no reliable records. Nothing
   calls back and nothing is allocated after body_sync_create.

   How a copy is held (a kinematic body driven to its poses, or a dynamic one corrected toward
   them) and how a body's class is honoured (collision filters of copies, priorities) are the
   seam's.

   Bytes from a peer are untrusted. A packet or record the seam cannot parse, or one whose
   values are out of range (outside the config's box and speeds included), is refused whole
   with BODY_SYNC_FORMAT: nothing of it is applied, the seam never asserts, never reads outside
   the bytes, and never hands Box3D a rotation it would refuse. */

typedef struct body_sync body_sync_t;

typedef struct body_sync_config {
    /* The endpoint's world. The seam reads and moves its bound bodies, never creates or
       destroys one, and never touches unbound bodies. */
    b3WorldId world;
    uint8_t seat;   /* this endpoint: BODY_SYNC_SEAT_HOST or a guest seat 1..seats-1 */
    uint32_t seats; /* 1..BODY_SYNC_SEATS_MAX, the host's included */
    uint32_t tick_hz; /* the fixed step, 1..1000 */
    /* The box every bound body stays in, metres, and the largest linear (m/s) and angular
       (rad/s) speeds: a pose or velocity from a peer outside them is FORMAT. Finite, min below
       max, speeds positive. body_sync_write_state never writes a value outside them: a
       position is clamped to the box, a velocity or spin scaled down to its limit, a velocity
       that is not a number sent as rest, and a body whose pose is not a number is not written
       at all; so an honest body never closes a session. A clamped pose reads like a true one:
       only the endpoint that simulates a body can tell it left the box, and it is the game
       there that notices and reports it (a guest to the host, which removes or returns the
       body). Every endpoint must create its seam with the same limits: body_sync_config_key
       carries them into the caller's handshake (its build key), where a mismatch is refused. */
    float bounds_min[3];
    float bounds_max[3];
    float max_speed;
    float max_spin;
    /* Bytes a state packet may hold, before the capacity of each body_sync_write_state: zero
       takes the default, 1000. */
    uint32_t state_budget;
    /* The Box3D category bits of this endpoint's own characters, 0 for none. When a body of
       class LIGHT becomes a copy, the seam takes these bits off the collision mask of each of
       its shapes, so a light copy never blocks this endpoint's character (another's character
       pushes it on the endpoint that simulates it). It puts back exactly the bits it took, on
       the same shapes, when the body is local again, unbound or the seam destroyed. Meanwhile
       the caller may change anything else of a copy's filters and add or remove shapes (one
       added is left as the caller made it), but must not set those bits on a copy. Other
       classes keep their masks. A body with more than BODY_SYNC_SHAPES_MAX shapes is refused
       at bind while this is set. */
    uint64_t character_category;
    /* Who owns a free body: HOST, the only mode, and create refuses any other. */
    body_sync_authority_mode_t authority;
} body_sync_config_t;

/* NULL when the config is out of range, its limits are too wide for the implementation's wire
   (the real one: every coordinate of the box below 2048 m in magnitude, max_speed below
   262144 m/s, max_spin below 524288 rad/s), its state_budget has no room for one widest record
   per seat and one more (the real one's staleness bound needs a record after the characters,
   counted as one a seat: more characters a seat need a budget with room for them),
   or memory is short. All memory is taken here, about 2.5 MB. */
body_sync_t *body_sync_create(const body_sync_config_t *config);
/* Everything two endpoints' seams must share, as one value a game folds into coop's build_key so
   builds that disagree are refused at the handshake (BUILD) before any state: the byte layouts of
   the state records and the late joiner's table, tick_hz, the authority
   mode, the box and the speed limits. Seat, seats and the rest of the config are this endpoint's
   own; a guest takes its seats from the host's WELCOME, so they agree without the key. */
uint64_t body_sync_config_key(const body_sync_config_t *config);
/* Puts back the mask bits it took off LIGHT copies (character_category); everything else a
   copy has stays as the seam set it: its pose, velocities, motion type and locks as a copy.
   Destroy the seam before its world. */
void body_sync_destroy(body_sync_t *sync);

/* Text of the last INVALID or FORMAT this seam returned, "" before any. */
const char *body_sync_last_error(const body_sync_t *sync);

/* ---- seats ---- */

/* A seat that is not joined gets no state and no records, and its bytes are INVALID. The
   order of a seat's state ticks holds within one session of it: a seat that joins again counts
   anew, and what it sent before is forgotten. The seam relies on the session's order: nothing
   of a seat arrives after its leave, and its join comes before the new session's packets. Every
   state record carries the body's whole block and a resting body is sent again at least every
   2 s, so a late joiner that dropped the host's states until its table bound the world holds it
   all within that. */
void body_sync_seat_joined(body_sync_t *sync, uint8_t seat);
/* On the host every body under that seat's authority returns to the host at once (its epoch
   grows), starting from the newest state that seat sent: pose, velocity, flags, hold and holder
   (a carried body still names its carrier, so it stays kinematic until the caller lets go,
   body_sync_set_holder to none, or unbinds the carrier, which lets go of it by the motion rule,
   from rest), its motion type by its hold as body_sync_is_local says, and
   that seat's pending claims are dropped. On a guest the host's leave ends nothing here: the
   caller ends the run. */
void body_sync_seat_left(body_sync_t *sync, uint8_t seat);

/* ---- bodies ---- */

typedef struct body_sync_bind {
    /* dynamic or kinematic as authored, never as a carry has it now: that type is its base, what
       the body goes back to when nobody holds it (body_sync_set_base_motion changes it later);
       static bodies are never bound */
    b3BodyId body;
    body_sync_class_t body_class;
    /* The seat that simulates it from the start: the host for scene bodies, a player's seat
       for its character. Every endpoint binds the same value. */
    uint8_t authority;
    /* The epoch it starts with: 0 for a body of the scene; the host's current epoch when a late
       joiner is given the table. */
    uint16_t number;
    /* What it starts with, the defaults for a body of the scene; a late joiner's table carries
       the host's, so a body in a hand at the join is bound held and kinematic, and does not fall
       before its owner's first state. A local body with a holder is made kinematic here. The
       holder is a body bound before this one (body_sync_table_apply binds holders first). */
    body_sync_hold_t hold;
    body_sync_id_t holder;
    uint8_t flags;
} body_sync_bind_t;

/* Binds `id` to a body of this endpoint's world. INVALID for a slot out of range, generation
   zero, a static body, a hold or flags out of range, or a holder that is not another bound body
   (body_sync_set_holder's rule); TAKEN when the slot holds a body. On the host TAKEN too for a generation
   equal modulo 16 to one it unbound from that slot less than the evidence cap and the longest
   playback delay ago (66 ticks at 60 Hz): the real seam's wire names a generation modulo 16, and
   the old one's late packets would read as the new body's. Another generation binds at once, so
   on TAKEN a game binds the slot's next generation (a pool with rising generations always can) or
   takes another free slot. */
body_sync_result_t body_sync_bind(body_sync_t *sync, body_sync_id_t id, const body_sync_bind_t *bind);

/* Forgets the body; the caller destroys it afterwards. Later bytes naming this id are stale:
   dropped and counted, never FORMAT. Every body that names it as its holder lets go: its holder
   is none from here, and one this endpoint simulates takes the motion rule (body_sync_is_local)
   at once, at rest if that turns it dynamic: its velocity was the carrier's. */
body_sync_result_t body_sync_unbind(body_sync_t *sync, body_sync_id_t id);

/* b3_nullBodyId when nothing is bound under `id`. */
b3BodyId body_sync_body(const body_sync_t *sync, body_sync_id_t id);

/* ---- a late joiner's table (body_sync_table.h) ---- */

/* Host: every body its seam has bound, with its id, owner, number, hold, holder, flags, base
   type, pose and velocities as the host has them now, and the source `source` names
   (BODY_SYNC_TABLE_SCENE for a body of the scene, else the template the game spawned it from).
   It writes only what body_sync_table_check takes from a joiner of the same config: a position
   clamped to the box and a velocity or spin scaled within its limit, as a state is sent; a
   rotation normalised; a holder the table would not name, or one that closes a chain of
   holders, written as none. The table's size; 0, the reason in `why`, when it does not fit
   `capacity` (BODY_SYNC_TABLE_MAX always does) or a body's pose is not a number. */
uint32_t body_sync_table_write(const body_sync_t *host, uint8_t (*source)(void *context, body_sync_id_t id), void *context, uint8_t *out,
                               uint32_t capacity, char *why, size_t why_size);

/* The joiner's world, as body_sync_table_apply changes it. Seats, bounds and speeds are the
   seam's config; these are the world's part of body_sync_table_limits_t. */
typedef struct body_sync_table_world {
    void *context; /* every callback's */
    uint32_t slots;          /* the world has slots 0..slots-1, at most BODY_SYNC_BODIES_MAX */
    uint32_t spawn_base;     /* scene bodies lie below it, spawned ones at or above */
    uint32_t template_count; /* spawn sources 0..template_count-1 */
    /* The world's own body of the scene in `slot` (below spawn_base): its id, or
       BODY_SYNC_ID_NONE when it has none there that a seam binds (a static body). */
    body_sync_id_t (*scene_id)(void *context, uint32_t slot);
    /* Makes template entry->source's body under entry->id at the entry's pose (its rotation a
       unit) and velocities; b3_nullBodyId when it cannot. */
    b3BodyId (*spawn)(void *context, const body_sync_table_entry_t *entry);
    /* Destroys the body under `id`: a scene body the host no longer has, or a spawn undone. */
    void (*remove)(void *context, body_sync_id_t id);
    /* The body to bind under `id` and its class, once the world holds every body of the table.
       Asked once per body, before any is bound or placed: the same answer must stand. */
    bool (*bind)(void *context, body_sync_id_t id, b3BodyId *body, body_sync_class_t *body_class);
} body_sync_table_world_t;

/* A late joiner takes the host's table into its world and a guest seam with nothing bound; all
   of it or none. Refused with nothing changed: a host seam or one with a body bound, a table
   body_sync_table_check refuses against the seam's config and `world`. Then every spawned body
   is made; then every body of the table is asked of `bind` and tested as body_sync_bind would
   take it (a static body, a class past CHARACTER, more shapes than BODY_SYNC_SHAPES_MAX under a
   character_category). A spawn that fails or a body the seam would not take undoes the spawns:
   the world is as it was. Only then does anything else change: each body takes its base type
   and is bound under the host's owner, number, hold, holder and flags (a holder before the
   bodies it holds), then placed where the host has it, rotation normalised, with its
   velocities; last, the scene bodies the table lacks are removed. A body in a hand at the join
   is held and kinematic here, one in flight flies under its owner, and neither falls before its
   owner's first state. A bind the seam still refuses there undoes every bind, base type and
   spawn before it returns false. False names the reason in `why`. */
bool body_sync_table_apply(body_sync_t *joiner, const uint8_t *data, uint32_t size, const body_sync_table_world_t *world, char *why,
                           size_t why_size);

/* A local body's opaque bytes (an animation state): up to BODY_SYNC_DATA_MAX, travelling with
   its state until acknowledged, as flags do. INVALID when not local or too long. On a copy,
   body_sync_data reads them as of the copy's playback time; when the played states carry none,
   it reads the newest the body's owner sent, which can lead the drawn pose.
   Returns the size written to `out`, at most `capacity`; 0 when none or nothing bound. */
body_sync_result_t body_sync_set_data(body_sync_t *sync, body_sync_id_t id, const void *data, uint32_t size);
uint32_t body_sync_data(const body_sync_t *sync, body_sync_id_t id, void *out, uint32_t capacity);

/* ---- authority ---- */

/* False when nothing is bound under `id`. */
bool body_sync_authority(const body_sync_t *sync, body_sync_id_t id, body_sync_authority_t *out);

/* True when this endpoint simulates the body now: its own pose goes out, nothing received
   moves it, and the caller may move it. While false the body is a copy: the seam owns its
   type, transform, velocity and motion locks (a copy is unlocked, so it turns to its owner's
   rotation), and the caller must not write them.

   Ownership rides every state record: the owner's seat and an epoch the host grows on every move
   it makes (a verdict, an assign, a take-back, a release, a seat's leave), and on a guest's records
   its intent: none, a claim or a release. A guest claims by simulating the body at once and
   stamping its records with the epoch after the host's it knows until a host state answers: a
   state at that epoch or later naming another owner turns the body back into a copy, one naming
   this guest confirms it, an older one changes nothing. It releases by stamping its final state
   with the epoch after its newest until the host's state reaches it. After each move the host
   sends a guest owner her own body until it hears her on the new epoch; she takes its block, not
   its pose. A lost packet needs no repair: the next record says it all again (README "Authority").

   The motion type follows the hold, never the last owner: whenever an endpoint gains or keeps
   authority (a claim, its grant, a take-back, a release, a seat's leave, a forced move), the
   seam sets a held body kinematic (its holder drives it) and any other its base type: the type
   it was bound with, so bind a body as authored (dynamic, or kinematic for one that stays so),
   until its owner sets another with body_sync_set_base_motion, which travels with the body to
   every endpoint and every later owner. A type set through Box3D alone on a body nobody holds
   lasts until its next move. A body that resumes free from a copy its owner drove kinematic (a
   carry) starts at rest: the driver's velocity was never its own. An endpoint that becomes local
   continues from what the last owner left: its block from the host's word (a guest), or the
   newest state received (the host); pose and velocities from the newest state received. A
   claimant's records carry no word on the block; on its grant it takes the host's block but for
   what it changed itself since its claim: the flags bit by bit, the holder, the base type, the
   locks and the data. The holder is not inherited: a claim, a grant and a forced move start with
   no holder, and only a seat that left hands its bodies back still naming their carrier. The owner
   changes a local body's motion type through Box3D; the seam reads it at collect and sends it, so
   a copy shows it. */
bool body_sync_is_local(const body_sync_t *sync, body_sync_id_t id);

/* Optimistic take: the body becomes local here at once and a claim goes to the host in every
   record of it until the host answers. A copy takes over within the call (its pose, velocities and
   motion as body_sync_is_local says), so what the caller does to the body from then on (a grab
   carries it to the hand) is never undone unless the claim is refused. On the host a claim takes
   effect at once and moves the epoch. A claim of a body already local only changes its hold; one
   made while its release waits claims again past the release. A claim that crosses another move
   of the body (a release, a verdict on another seat's claim, an assign) reads as refused: a caller
   still holding the grab claims once more. */
body_sync_result_t body_sync_claim(body_sync_t *sync, body_sync_id_t id, body_sync_hold_t hold);

/* Guest: authority by touch. Every copy marked touchable (body_sync_set_touchable) that the host
   owns, nobody holds, not in flight (a hold until settled) and with a dynamic base, that a body this endpoint simulates is about to meet, is
   claimed with BODY_SYNC_HOLD_UNTIL_SETTLED: it takes over at once, as body_sync_claim, so this
   endpoint's next step pushes it as a solo world would, with no round trip. "About to meet": a
   shape of the copy lies within the bounds of a shape of this endpoint's own character, or of a
   body this call took earlier, moving at 0.5 m/s or 2 rad/s, grown by its velocity over one step and `margin` metres, and the two shapes'
   filters collide once the copy is local (the character bits put back). A body so taken is
   searched from in turn, at rest or not, so a pile in contact goes over within the call. A throw
   takes nothing: its flight goes back at its first touch of a copy, and the host meets it as solo. At most
   `max` claims; their ids go to `claimed` when not NULL. Returns how many; 0 on the host.
   Call it after body_sync_apply and the caller's own actions, before the step. The host answers
   these claims as any (its default: granted while it owns the body and nobody holds it, so the
   first claimant wins); the body comes back to it at rest (BODY_SYNC_HOLD_UNTIL_SETTLED). */
uint32_t body_sync_claim_touched(body_sync_t *sync, float margin, body_sync_id_t *claimed, uint32_t max);

/* Whether body_sync_claim_touched may take the body: a loose thing her push moves (a chair, a box,
   heavy or light), never a person, a pane or another body whose touch the host judges. False at
   bind; this endpoint's own choice, never sent. UNKNOWN when nothing is bound under `id`. */
body_sync_result_t body_sync_set_touchable(body_sync_t *sync, body_sync_id_t id, bool touchable);

/* The local endpoint gives the body back to the host with no holder; on the host it only clears
   the hold and the holder. INVALID when the body is not local here or no host is joined. A guest
   goes on simulating the body, its records carrying it as the final state, until the host's state
   reaches the release's epoch; then it is a copy. A confirmed owner's release carries her block
   (flags, data, base type, locks), which the host keeps. Released while its claim still waits (a
   cancellation), the body is the host's from her final pose but with the host's own block if the
   host grants that claim, and stays with its owner if not. */
body_sync_result_t body_sync_release(body_sync_t *sync, body_sync_id_t id);

/* Host only: the next claim waiting for an answer, each polled once. Answer every polled claim:
   there is no answer limit, so an unanswered one keeps its claimant waiting for ever. */
bool body_sync_poll_claim(body_sync_t *sync, body_sync_claim_event_t *out);

/* Host only: the answer to a polled claim, which moves the epoch to the claim's. Granted: the
   claimant simulates the body from now on with the claim's hold and no holder (a claim with
   `release` set gives it to the host from her final state instead). Refused: the owner keeps it,
   and the claimant's copy turns back into one when the new epoch reaches her. UNKNOWN when that
   claim is no longer pending (a newer one replaced it, its seat left, the body was unbound, another
   move reached its epoch, or it was answered): the caller drops the event. */
body_sync_result_t body_sync_answer(body_sync_t *sync, const body_sync_claim_event_t *claim, bool granted);

/* Host only: a forced move that answers no claim (taking a prize back, a removal, a game
   rule). The body continues on `seat` from its newest state, velocities included, with `hold`
   and no holder, under a new epoch. A move to the seat that owns it already only moves the
   epoch: that owner goes on as she is. A move to the host's own seat takes over within the call,
   as a claim does: what the caller does to the body from then on (a recall puts it home at rest)
   is never undone; a body granted away in the same tick, never a copy yet, goes on as the host
   simulates it. Pending claims of the body stay pending while their epoch is still ahead. */
body_sync_result_t body_sync_assign(body_sync_t *sync, body_sync_id_t id, uint8_t seat, body_sync_hold_t hold);

/* The character carrying a local body; it travels with the body's state. A holder is another
   bound body, and no chain of holders comes back to a body: INVALID for an unbound id (another
   generation of a bound slot included), the body itself, a body it holds directly or through
   others, and when not local. BODY_SYNC_ID_NONE lets go: the body takes the motion rule
   (body_sync_is_local) at once, its base type, keeping its velocities (a throw sets them after). */
body_sync_result_t body_sync_set_holder(body_sync_t *sync, body_sync_id_t id, body_sync_id_t holder);

/* State bits of a local body carried with its pose (low BODY_SYNC_FLAG_BITS, the caller's
   meaning). On a copy they read what its owner last sent. */
body_sync_result_t body_sync_set_flags(body_sync_t *sync, body_sync_id_t id, uint8_t flags);
uint8_t body_sync_flags(const body_sync_t *sync, body_sync_id_t id);

/* The type a local body takes whenever nobody holds it, at once when nobody does now and at
   every later move of authority (a mannequin authored kinematic and knocked over falls on as
   dynamic whoever simulates it next). It travels with the body's motion, so every later owner
   keeps it; body_sync_authority reads it. INVALID when not local. */
body_sync_result_t body_sync_set_base_motion(body_sync_t *sync, body_sync_id_t id, bool kinematic);

/* ---- contact reports ---- */

/* The epoch a contact report of a local body names: the ownership its states carry. False when
   nothing is bound, the body is not local, or its claim still waits: the caller keeps such a
   report until this turns true (its claim confirmed) and drops it if the body turns back into a
   copy, so a report never outruns the claim it rests on. */
bool body_sync_contact_epoch(const body_sync_t *sync, body_sync_id_t id, uint16_t *epoch);

/* Host only: whether `seat` may report a contact of its body `agent` under `epoch`
   (body_sync_contact_epoch on the reporter). Every argument may come from a peer's bytes:
   anything out of range, unbound, of an old generation, the host's own seat, a seat not joined,
   or a guest calling is STALE; the call never asserts.
   - OK while the seat owns the agent under that epoch.
   - OK within 1 s after that ownership ended, however it ended: what she sent before she heard of
     the end, a report the reliable lane resent twice included.
   - STALE otherwise: an epoch the seat never held, an older ownership than its newest ended one,
     any ownership from before a seat joined again.
   The seam judges no geometry and no effect. Effects are idempotent by the game's own dedupe per
   target, across owners and epochs: in the grace after a handover the old owner and the new one may
   both report the same physical contact, and after any end the host's own simulation may meet the
   same target again. */
body_sync_contact_verdict_t body_sync_check_contact(const body_sync_t *sync, uint8_t seat, body_sync_id_t agent, uint16_t epoch);

/* ---- the tick ---- */

/* One state packet's payload from `seat`, stamped with the sender's tick. A guest takes state
   from the host only; the host takes from a guest the states of the bodies she owns (stamped
   with an epoch of her ownership), her claims and her releases, and drops the rest as rejected.
   A state older than the newest one taken of that ownership is stale. Applied at the next
   body_sync_apply. */
body_sync_result_t body_sync_receive_state(body_sync_t *sync, uint8_t seat, uint32_t tick, const uint8_t *data, uint32_t size);

/* Before the step: copies are moved toward their poses for `tick` (how, buffer or none, is the
   implementation's), ownership changes received so far take effect, and a body that became
   local continues from its newest state as body_sync_is_local says. */
void body_sync_apply(body_sync_t *sync, uint32_t tick);

/* After the step and the caller's contact judging: reads the poses, velocities and motion
   types of local bodies for sending and ends settled holds. */
void body_sync_collect(body_sync_t *sync, uint32_t tick);

/* One state packet for `seat`: writes at most `capacity` bytes, sets *size and returns true;
   false when this tick has nothing more for that seat. A budgeted sender writes at most one
   packet per seat between two body_sync_collect calls. A capacity below 64 writes nothing. The capacity is what the transport carries after
   its own prefix (coop_session_state_max).

   The host sends the other guests a guest's bodies as its world plays them back, on its own
   clock. The seam needs the fates: without body_sync_unresolved and body_sync_resolve nothing is
   acknowledged, so sleeping bodies stay due at half a packet a tick each and the data rides
   every record (about 1 KB a tick for 200 sleeping bodies, against one record per body every
   2 s once acknowledged). */
bool body_sync_write_state(body_sync_t *sync, uint8_t seat, uint8_t *buffer, uint32_t capacity, uint32_t *size);
/* The smallest capacity a paced sender (coop_pace) may offer body_sync_write_state and still
   carry state, headers included, never below 64: the real seam's room for one widest record a
   seat and one more (its staleness bound). */
uint32_t body_sync_state_budget_min(const body_sync_t *sync);

/* The packet last written for `seat` left with this session number (coop_session_send_state);
   call nothing when the send failed, the packet then counts as lost. */
void body_sync_state_sent(body_sync_t *sync, uint8_t seat, uint32_t number);

/* Packet numbers sent to `seat` whose fate the seam still wants; the caller answers each with
   body_sync_resolve from coop_session_packet_fate once it is final. */
uint32_t body_sync_unresolved(const body_sync_t *sync, uint8_t seat, uint32_t *numbers, uint32_t max);
void body_sync_resolve(body_sync_t *sync, uint8_t seat, uint32_t number, bool arrived);

/* ---- what is drawn ---- */

/* The offset of a body's drawn pose from its physics pose: smoothing of a move that only the
   eye sees. False when nothing is bound. rotation is x, y, z, w and
   applies before the offset. The real seam hands it a copy's placement and a body's change
   between copy and local, so the drawn pose does not jump, and decays it every apply toward
   identity; a body that turned local keeps it until it has decayed. A local body never gains
   a new one; physics never sees it. */
bool body_sync_render_offset(const body_sync_t *sync, body_sync_id_t id, float position[3], float rotation[4]);

/* The caller teleported a local body (a recall home, a respawn) with b3Body_SetTransform: it is
   drawn where physics has it from now on, its render offset dropped, so a take-over's smoothing
   just before (body_sync_assign) does not draw it off the new pose. UNKNOWN for an id not bound,
   INVALID for a copy, whose pose is its owner's. */
body_sync_result_t body_sync_teleported(body_sync_t *sync, body_sync_id_t id);

/* Measurement: the owner's tick a copy shows now, in that owner's tick count; for a local body
   the endpoint's own last collect tick. False when unknown, and while a copy has no state to
   play: one turned back into a copy, until the next apply drives it and its owner's first state
   since has come. */
bool body_sync_playback(const body_sync_t *sync, body_sync_id_t id, double *owner_tick);

/* The tick this endpoint's copies of `seat`'s bodies show now, whatever bodies it has: on the
   host a guest's own clock (her playback timeline); on a guest the host's clock for every other
   seat, since the host sends its whole world, another guest's bodies as it plays them back. This
   endpoint's own seat reads its last apply tick. False while unknown. A game holds a relayed cue
   (body_sync_cues.h) until this reaches the cue's tick. */
bool body_sync_seat_playback(const body_sync_t *sync, uint8_t seat, double *owner_tick);

/* A LIGHT copy whose shapes still meet this endpoint's characters (character_category): the
   host's dynamic copy of a guest's throw. Every other LIGHT copy lets them through. */
bool body_sync_meets_characters(const body_sync_t *sync, body_sync_id_t id);

/* Measurement: the round trip to a seat in ticks, from a state packet's send to its arrival fate
   (body_sync_resolve), smoothed; 0 before the first fate. */
float body_sync_round_trip(const body_sync_t *sync, uint8_t seat);

/* ---- measurements ---- */

bool body_sync_traffic(const body_sync_t *sync, uint8_t seat, body_sync_traffic_t *out);

/* Measurement: bodies bound, local and by owner, and the jumps hidden so far. */
void body_sync_census(const body_sync_t *sync, body_sync_census_t *out);

/* Measurement: the census and every path's traffic at once (body_sync_stats_format prints it). */
void body_sync_stats(const body_sync_t *sync, body_sync_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif
