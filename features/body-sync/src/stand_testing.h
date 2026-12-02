#ifndef BODY_SYNC_STAND_TESTING_H
#define BODY_SYNC_STAND_TESTING_H

/* Reach into a running stand for tests that plant a defect and require a check to catch it:
   a check that passes on a planted defect proves nothing. Not for games. */

#include "features/body_sync/body_sync_stand.h"
#include "stand_world.h"

stand_world_t *stand_testing_world(body_sync_stand_t *stand, uint32_t endpoint);
/* Every carry in `world` holds its body `metres` in front of the capsule's centre, whatever the
   body's depth: a deep body ends up inside her. */
void stand_testing_plant_hold_forward(stand_world_t *world, float metres);
/* A heavy body is thrown as a light one: the ballistic arc at the light throw speed. */
void stand_testing_plant_heavy_throw_light(body_sync_stand_t *stand);
body_sync_t *stand_testing_sync(body_sync_stand_t *stand, uint32_t endpoint);
/* Applies a host effect to `target` as if a claim from 1 m away had been accepted. */
bool stand_testing_effect(body_sync_stand_t *stand, stand_effect_t effect, body_sync_id_t target);
/* Records a guest as left without its session ending. */
void stand_testing_mark_left(body_sync_stand_t *stand, uint8_t seat);
/* A stand record (family byte first) reaching the host from guest `seat` now, as the network
   would hand it, stamped with that guest's tick: parsed, then judged at the host's next tick.
   False when it was not taken. */
bool stand_testing_record(body_sync_stand_t *stand, uint8_t seat, const uint8_t *data, uint32_t size);
/* A `send` action's record as `sender` writes it, its size or 0 when it does not fit; and bytes
   handed to `endpoint`'s blob reader as from `seat`: false when refused. */
uint32_t stand_testing_blob(body_sync_stand_t *stand, uint32_t action, uint8_t sender, uint8_t *out, uint32_t capacity);
bool stand_testing_blob_in(body_sync_stand_t *stand, uint32_t endpoint, uint8_t seat, const uint8_t *data, uint32_t size);
/* The host's late-joiner table now, its size or 0 when it does not fit; and bytes handed to
   `endpoint`'s table reader: false when refused (a table it takes binds into its world). */
uint32_t stand_testing_table(body_sync_stand_t *stand, uint8_t *out, uint32_t capacity);
bool stand_testing_table_in(body_sync_stand_t *stand, uint32_t endpoint, const uint8_t *data, uint32_t size);
/* The guest endpoint rebuilt as a late joiner before its table: a seam with nothing bound. */
bool stand_testing_fresh_joiner(body_sync_stand_t *stand, uint32_t endpoint);
/* Why `endpoint`'s last table was refused ("" before any): by its apply, or for the host's
   endpoint 0 by stand_testing_table's write. */
const char *stand_testing_table_why(const body_sync_stand_t *stand, uint32_t endpoint);
/* The same with the coop stamp the guest put on it, which a hostile guest forges. */
bool stand_testing_record_stamped(body_sync_stand_t *stand, uint8_t seat, uint32_t stamp, const uint8_t *data, uint32_t size);
/* Cues `endpoint` refused as FAR: stamped far from its picture of their origin. */
uint32_t stand_testing_cue_implausible(const body_sync_stand_t *stand, uint32_t endpoint);
/* A cue `seat` makes now, as its own punch or contact would (played there, in the run's record):
   its sequence, for a claim a test hands the host with stand_testing_record; 0 when none. */
uint16_t stand_testing_cue(body_sync_stand_t *stand, uint8_t seat);
/* Planted defects for cues: every endpoint plays a copy or an older cue its window saw
   (dedup off), or plays its own cue when the host's copy comes back (an echo played again). */
void stand_testing_plant_cue_dedup_off(body_sync_stand_t *stand);
void stand_testing_plant_cue_echo(body_sync_stand_t *stand);
/* The host pins every body of a departed seat to the pose its takeover found it in, every tick:
   the authority passes and nothing simulates them. */
void stand_testing_plant_orphans_frozen(body_sync_stand_t *stand);
/* The host relays a guest's cue with the guest's own tick, not moved onto its clock line. */
void stand_testing_plant_cue_no_restamp(body_sync_stand_t *stand);
/* `endpoint` takes every stand record that carries a cue a second time, right after the next one
   that does: a late copy behind a newer cue, as a doubling and reordering path would hand it. One
   call for each endpoint so planted. */
void stand_testing_plant_cue_replay(body_sync_stand_t *stand, uint32_t endpoint);
/* The host queues `count` stand records of `type` (a cue of its own, or a removal of an id no
   endpoint binds) for guest `seat` now, as a burst would fill the queue; returns how many it took. */
uint32_t stand_testing_flood(body_sync_stand_t *stand, uint8_t seat, stand_record_type_t type, uint32_t count);
/* The same from guest `endpoint` to the host: hit claims of an id no endpoint binds. */
uint32_t stand_testing_flood_to_host(body_sync_stand_t *stand, uint32_t endpoint, uint32_t count);
/* Guest `endpoint` takes a cue record from the host now: origin, sequence and the origin's tick. */
void stand_testing_cue_in(body_sync_stand_t *stand, uint32_t endpoint, uint8_t origin, uint16_t sequence, uint32_t tick);
/* `endpoint` resets seat `seat`'s cues as a leave or a rejoin does. */
void stand_testing_cues_reset(body_sync_stand_t *stand, uint32_t endpoint, uint8_t seat);
/* Cues of `origin` (`sequence`, or any for 0) `endpoint` holds for its picture now. */
uint32_t stand_testing_held(const body_sync_stand_t *stand, uint32_t endpoint, uint8_t origin, uint16_t sequence);
/* Cues of `origin` `endpoint` played early: pushed out of a full hold or past its wait. */
uint32_t stand_testing_cue_early(const body_sync_stand_t *stand, uint32_t endpoint, uint8_t origin);
/* `endpoint` loses its copy of `player`'s character: unbound and destroyed there alone. */
void stand_testing_drop_copy(body_sync_stand_t *stand, uint32_t endpoint, uint8_t player);
/* Stand records of `type` `endpoint` took so far, and the records its full queues lost. */
uint32_t stand_testing_records_in(const body_sync_stand_t *stand, uint32_t endpoint, stand_record_type_t type);
uint32_t stand_testing_records_lost(const body_sync_stand_t *stand, uint32_t endpoint);
/* The tick `endpoint` stamps its states and records with now. */
uint32_t stand_testing_tick(body_sync_stand_t *stand, uint32_t endpoint);
/* For the next `ticks` of `endpoint`, the velocity its seam reads of `body` at collect, and so
   declares in its states, is `add` more than the body's own; the body moves as it would. A peer
   lying about its speed. */
void stand_testing_plant_declared_velocity(body_sync_stand_t *stand, uint32_t endpoint, body_sync_id_t body, const float add[3], uint32_t ticks);
/* The host's limits on an impact claim, and on a catch (a grab of another guest's flight), read
   `reach_scale` times the seam's reach and `approach_scale` times its approach (1 and 1
   unplanted): an approach of 0 refuses every honest claim of a throw, an infinite reach takes a
   claim or a catch of a body far from its agent. */
void stand_testing_plant_claim_limits(body_sync_stand_t *stand, float reach_scale, float approach_scale);
/* The host reads a catch's gap `metres` farther than the seam measures it: the catcher's evidence
   off by that much. */
void stand_testing_plant_catch_offset(body_sync_stand_t *stand, float metres);
/* Guest `player`'s grabs claim `hold` and name no holder, though her character carries the body: a
   forged catcher that would keep a caught body a flight. */
void stand_testing_plant_catch_hold(body_sync_stand_t *stand, uint32_t player, body_sync_hold_t hold);

/* Planted defects for the lag-aligned gap: state packets every endpoint takes are stamped
   `ticks` later than they were sent (a copy then shows its owner a tick early for the tick it
   names), and what a guest draws of the bodies it simulates is moved `metres` along x from what it
   simulates and sends (a render offset that never decays on a local body). */
void stand_testing_plant_shift(body_sync_stand_t *st, uint32_t ticks);
/* The stand dates action `action`'s input (its index in the scenario) `ticks` of its actor's ticks
   before the tick it acts in, the actor's world running on meanwhile: an own action that waited. */
void stand_testing_plant_own_late(body_sync_stand_t *st, uint32_t action, uint32_t ticks);
/* Guest `endpoint` ignores the host's removals: a body the host broke stays on its world. */
void stand_testing_plant_keep_broken(body_sync_stand_t *st, uint8_t endpoint);
void stand_testing_plant_drift(body_sync_stand_t *st, float metres);
/* What a guest draws of a predicted copy in its pause is moved `metres` along x: a lead on the
   playback tick, as this guest's own answer to its touch draws ahead of it. */
void stand_testing_plant_lead(body_sync_stand_t *st, float metres);
/* At the end of tick `tick`, the first light body guest 1 simulates (`local`) or holds as a copy is
   moved `metres` along x outside the seam: a seam move of a local body, or a copy knocked off its
   rest. */
void stand_testing_plant_jolt(body_sync_stand_t *st, uint32_t tick, float metres, bool local);
/* At the first tick a body's owner on `endpoint` turns from a guest to the host, that endpoint's
   body is moved `metres` along x outside the seam before the tick is drawn, once: a return that
   places the picture off. */
void stand_testing_plant_return_place(body_sync_stand_t *st, uint32_t endpoint, float metres);
/* From the end of tick `tick`, the render offset the local correction reads of the first light
   body guest 1 simulates then carries `metres` more along x and a turn of `radians` about y: the
   seam setting an offset on a body the guest simulates, with no physics move. */
void stand_testing_plant_offset(body_sync_stand_t *st, uint32_t tick, float metres, float radians);
/* From the next tick, `endpoint`'s copy of the scene body `body` is held kinematic and still, a
   wall a walker cannot push (the reference run of `expect pace` has no plant). Up to 8 bodies,
   one call each, on one endpoint. */
void stand_testing_plant_wall(body_sync_stand_t *st, uint32_t endpoint, const char *body);
/* `expect pace` holds the walk to the others acting on time only, as if the network delayed
   nothing the walker meets. */
void stand_testing_plant_pace_on_time(body_sync_stand_t *st);
/* The copy's jolt `count` times from `tick`, every `every` ticks, back and forth: a held copy
   churned in steps too small for one tick's snap (the driven body's rest window, stand_logic.h). */
void stand_testing_plant_jitter(body_sync_stand_t *st, uint32_t tick, float metres, uint32_t every, uint32_t count);
/* For `ticks` ticks from `tick`, guest 1 records the first light copy of a host body it holds as
   a prediction with its pull paused, whatever the seam does: a pause held past the layer's chain
   cap. */
void stand_testing_plant_pause(body_sync_stand_t *st, uint32_t tick, uint32_t ticks);
/* For `ticks` ticks from `tick`, the host's awake body of the first light copy guest 1 holds is
   moved `metres` along x after every tick, outside physics: a creep its velocity, the run's rest
   speed, never shows. With `copy`, that copy creeps instead, held kinematic and still between the
   moves as stand_testing_plant_wall holds one: a copy crept off its host body at rest. */
void stand_testing_plant_creep(body_sync_stand_t *st, uint32_t tick, float metres, uint32_t ticks, bool copy);
/* As stand_testing_plant_creep on the host body, but it turns `radians` about its own centre and
   the vertical after every tick instead of moving: a turn its position never shows. */
void stand_testing_plant_turn(body_sync_stand_t *st, uint32_t tick, float radians, uint32_t ticks);

#endif
