#ifndef BODY_SYNC_PLANT_H
#define BODY_SYNC_PLANT_H

/* Planted defects of the real seam, for tests that require a check to catch them: a check that
   passes on a planted defect proves nothing. Not for games. */

#include "features/body_sync/body_sync.h"

/* Every take's evidence on this host reads an unbounded reach: a take of any body is granted. */
void body_sync_plant_take_reach_unbounded(body_sync_t *sync);
/* This host's evidence of contacts and takes grows over the gaps in what it took: a state's ray
   and bend over any ticks to the contact, a chord of any spacing on the sender's span, a silent
   seat's states standing for the whole ownership. */
void body_sync_plant_evidence_grows_over_gaps(body_sync_t *sync);
/* This host reads a contact's approach as the fastest step of the agent's whole ring of states,
   not the steps at the contact. */
void body_sync_plant_approach_from_ring(body_sync_t *sync);
/* This host's evidence stands however long ago it took the states: a claim may name any tick
   the ring still holds. */
void body_sync_plant_evidence_age_unbounded(body_sync_t *sync);
/* This side's bodies rest whenever Box3D keeps them asleep, a body moved by transform included:
   a carried body goes out no more once its rest pose is acknowledged. */
void body_sync_plant_transform_sleep(body_sync_t *sync);
/* This host gives a contact claim no grace after the agent's ownership ended: the claim of a
   flight its own release ended, sent behind that release, is refused. */
void body_sync_plant_end_grace_zero(body_sync_t *sync);
/* This host keeps a recalled seat's old number standing for its contact claims: a recall (an
   assign while the seat owned the body) drops none of the claims the seat sent before it heard. */
void body_sync_plant_recall_keeps_number(body_sync_t *sync);
/* This host keeps what it received of a body's old owner when it moves the body to another guest
   (a catch): its hold, holder, flags, data and pose read as the new owner's until her states
   come, and a host claim before them goes on from the old owner's flight. */
void body_sync_plant_move_keeps_received(body_sync_t *sync);
/* This host judges an agent's contacts on its ring of 12 states alone: a claim the record lane
   resent, which lands past them, has no evidence. */
void body_sync_plant_agent_ring_off(body_sync_t *sync);
/* This host's handover of a copy between guests keeps the old owner's received state and plays
   on its snapshots; only the authority forgets the old owner. A host claim before the new owner's
   first state then goes on with the old owner's flight. */
void body_sync_plant_handover_keeps_flight(body_sync_t *sync);
/* This host steers a guest's flight it holds dynamic to the guest's newest state, not its
   playback pose, as fast as the correction asks: the copy closes its delay on top of the
   thrower's speed and strikes the host's bodies faster than the thrower's own body did. */
void body_sync_plant_copy_catch_up(body_sync_t *sync);
/* This host drives a dynamic copy whose playback passed its newest state on with that state's
   velocity: a flight whose release has not come keeps pressing what it hit. */
void body_sync_plant_waiting_drive(body_sync_t *sync);
/* This host goes on from the newest state received of a body a guest let go after it: a flight
   its contact ended resumes from before the contact, flying on into what it struck. */
void body_sync_plant_resume_newest(body_sync_t *sync);
/* This host drives a guest's flight it holds dynamic as fast as its correction asks: catching up
   its playback, the copy strikes faster than the owner's body did. */
void body_sync_plant_flight_catch_up(body_sync_t *sync);
/* This host drives a frozen flight back to its newest state's pose: a flight whose release is
   late is pulled back to where it was before its contact, and hovers there near the host's bodies. */
void body_sync_plant_frozen_drive(body_sync_t *sync);
/* This side's render offsets never close: every placement's glide holds its copy off its physics
   for good, the catch-up that does not end. */
void body_sync_plant_offset_holds(body_sync_t *sync);
/* A body this side takes over from its copy keeps the motion type its last owner sent, not the
   hold's: a carry taken back hangs kinematic with nobody holding it. */
void body_sync_plant_adopt_received_type(body_sync_t *sync);
/* Every render offset in the process closes by the share alone: an offset of up to 1 m steps more
   than 5 cm a tick. The law is one for all seams, so this plant is too. */
void body_sync_plant_offset_uncapped(body_sync_t *sync);
/* This side places a copy on its owner's pose even where that lies inside a body it simulates:
   the layer's snap puts a copy into the runner who pushes it, a driven copy lands in her at a
   placement. */
void body_sync_plant_place_in_agent(body_sync_t *sync);
/* This side takes a copy over keeping its render offset: the glide goes on in a body it simulates. */
void body_sync_plant_take_unbaked(body_sync_t *sync);
/* This side bakes a taken copy's drawn pose even where it lies inside a body it simulates. */
void body_sync_plant_bake_unchecked(body_sync_t *sync);
/* This host's late-joiner table names every body free, with no hold and no holder: a joiner binds
   a body in a hand as a free one, and it falls before its owner's first state. */
void body_sync_plant_table_drops_hold(body_sync_t *sync);
/* This host leaves a departed seat's bodies under that seat: nobody simulates them, and they
   hang where the guest's last state put them. */
void body_sync_plant_seat_left_keeps_bodies(body_sync_t *sync);
/* This guest gives a body back at rest once its rest pose arrived, without the host's word that
   its copy stands on it. */
void body_sync_plant_rest_unconfirmed(body_sync_t *sync);
/* This host leaves its copy of a resting guest's body where its world settled it within a step of
   the copy grid, and goes on from that pose at the return. */
void body_sync_plant_rest_dead_zone(body_sync_t *sync);
/* This side's body at rest keeps its own pose, not the one its rest record decodes to. */
void body_sync_plant_rest_unquantized(body_sync_t *sync);
/* This guest drives a copy in the rest hold to its owner's step as a kinematic sweep. */
void body_sync_plant_hold_sweep(body_sync_t *sync);
/* The rest hold turns a copy kinematic, dropping the contacts of what rests on it, instead of pinning it. */
void body_sync_plant_hold_kinematic(body_sync_t *sync);
/* A body this side returns enters the rest hold at once though a body it still owns leans on it. */
void body_sync_plant_return_drops_lean(body_sync_t *sync);
/* A copy of a resting owner is set on the rest pose again every tick its solver moved it. */
void body_sync_plant_rest_replaced(body_sync_t *sync);
/* An agent's copy of a still owner held off her pose by what it touches is driven onto it still. */
void body_sync_plant_agent_pressed(body_sync_t *sync);
/* This side lets a body it owns by interaction take with motion gained after it rested. */
void body_sync_plant_correction_takes(body_sync_t *sync);
/* This side sets a sleeping body of its own outside the config box on its clamped rest pose. */
void body_sync_plant_rest_out_of_box(body_sync_t *sync);
/* This guest releases on the host's word without checking the rest still holds now. */
void body_sync_plant_release_drifted(body_sync_t *sync);
/* This host sets a body returned at rest on her rest pose, wherever its copy stands. */
void body_sync_plant_return_placed(body_sync_t *sync);
/* This side forgets a correction's shove once the step that made it is over. */
void body_sync_plant_shove_forgotten(body_sync_t *sync);
/* This side keeps a correction's shove on a character, or on a body one carries, for as long as it
   moves no faster than the shove: her walk slowed by a resting copy is taken for the shove's tail. */
void body_sync_plant_shove_kept_on_agents(body_sync_t *sync);
/* This side's rest hold takes a copy held until settled too: a flight at rest is pinned. */
void body_sync_plant_rest_held_on_flights(body_sync_t *sync);

#endif
