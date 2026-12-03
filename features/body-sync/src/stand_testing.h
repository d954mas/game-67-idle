#ifndef BODY_SYNC_STAND_TESTING_H
#define BODY_SYNC_STAND_TESTING_H

/* Reach into a running stand for tests. Not for games. */

#include "features/body_sync/body_sync_stand.h"
#include "stand_world.h"

stand_world_t *stand_testing_world(body_sync_stand_t *stand, uint32_t endpoint);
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

#endif
