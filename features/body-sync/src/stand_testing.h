#ifndef BODY_SYNC_STAND_TESTING_H
#define BODY_SYNC_STAND_TESTING_H

/* Reach into a running stand for tests. Not for games. */

#include "features/body_sync/body_sync_stand.h"
#include "stand_world.h"

stand_world_t *stand_testing_world(body_sync_stand_t *stand, uint32_t endpoint);
body_sync_t *stand_testing_sync(body_sync_stand_t *stand, uint32_t endpoint);
/* A stand record (family byte first) reaching the host from guest `seat` now, as the network
   would hand it, stamped with that guest's tick: parsed, then judged at the host's next tick.
   False when it was not taken. */
bool stand_testing_record(body_sync_stand_t *stand, uint8_t seat, const uint8_t *data, uint32_t size);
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
/* Records of `kind` `endpoint` took so far, the adapter's spawns and unbinds among them, and the
   records its full queues lost. */
uint32_t stand_testing_records_in(const body_sync_stand_t *stand, uint32_t endpoint, body_sync_stand_kind_t kind);
uint32_t stand_testing_records_lost(const body_sync_stand_t *stand, uint32_t endpoint);
/* The tick `endpoint` stamps its states and records with now. */
uint32_t stand_testing_tick(body_sync_stand_t *stand, uint32_t endpoint);

#endif
