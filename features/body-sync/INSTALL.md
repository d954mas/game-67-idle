# Install body sync

## Link

The feature compiles in place. Add the modules it stands on first, then this
one, after defining the consuming target:

```cmake
set(NET_LINK_DIR "${GAME_REPO_ROOT}/features/net-link")
set(NET_BITS_DIR "${GAME_REPO_ROOT}/features/net-bits")
set(COOP_NET_DIR "${GAME_REPO_ROOT}/features/coop-net")
set(BODY_SYNC_DIR "${GAME_REPO_ROOT}/features/body-sync")
add_subdirectory("${NET_LINK_DIR}" "${CMAKE_BINARY_DIR}/net-link")
add_subdirectory("${NET_BITS_DIR}" "${CMAKE_BINARY_DIR}/net-bits")
add_subdirectory("${COOP_NET_DIR}" "${CMAKE_BINARY_DIR}/coop-net")
add_subdirectory("${BODY_SYNC_DIR}" "${CMAKE_BINARY_DIR}/body-sync")
target_link_libraries(game PRIVATE body_sync_coop)
```

`body_sync_coop` is the adapter that drives the seam over one coop-net session and
brings `body_sync`, `coop_net` and `net_link` with it. A game on another session
links `body_sync` alone and writes the glue itself (below, "Use the seam without
the adapter").

`body_sync` brings Box3D through `features/box3d/cmake/Box3D.cmake` and links
`nt::box3d` publicly, since its header names `b3BodyId`. A game that plays cues links
`body_sync_cues` (`body_sync_cues.h`, the cue ids) beside it. A game that ships
the seam links only `body_sync` and, with cues, `body_sync_cues`; the stand (`body_sync_stand`, `body_sync_stand_logic` and the command line
`body_sync_stand_cli`) is for tests and tools. Pass `body_sync_write_state` the session's `coop_session_state_max` as
the capacity: the link's limit less the session's own header. Record
the source and version of each feature from its `feature.json` in the game's
`dependencies.json`.

## Use the adapter

1. Open the game's link with `coop_session_lanes()` (net-link's simulator, Steam's
   IP or P2P link). Fill `body_sync_coop_config_t`: the link, host or guest, the
   seat count (host), the game's own `build_key` (content and record tables; the
   adapter folds in the seam's key and its envelope's), the world key, the seam's
   config without seat and seats, the world callbacks (`body_sync_table_world_t`:
   scene ids, spawn of a template, remove, bind), and for development the link's
   `fake` network. A guest's `player_key` is the same on every join of one
   game instance, so a reconnect or a relaunch finds its seat: zero keys the
   seat by the account alone; a launch of several windows of one account gives
   each its window index.
2. `body_sync_coop_create`. The host binds its world's bodies on
   `body_sync_coop_seam` at once. A guest's seam comes at the WELCOME event and
   is empty; the event's `data` is the host's world key, so a guest that joined
   without one builds that world into the seam's `world` before READY; at READY the host's world is in it (its baseline, applied through
   the world callbacks), and only then do states, records and spawns reach it.
3. Each tick: `body_sync_coop_set_time`, `body_sync_coop_poll` until false;
   while `body_sync_coop_ready`: `body_sync_coop_apply`, the game's actions
   (claims and releases through `body_sync_coop_claim` / `_release`), on the
   host `body_sync_coop_poll_claim` and `_answer`, `b3World_Step`, the game's
   contact judging, `body_sync_collect(seam, body_sync_coop_tick(coop))`; then
   `body_sync_coop_end_tick` every tick.
4. The host: `body_sync_coop_spawn` for a body made at run time (bound and told
   to every guest), `body_sync_coop_unbind` before destroying one,
   `body_sync_coop_bind_character(seat, id)` on each SEAT_JOINED (a joiner hears
   every character as it stands at its baseline). Never call the seam's own
   claim, release, poll_claim, answer or unbind beside the adapter. Game records
   go through `body_sync_coop_send_record` with `BODY_SYNC_COOP_SHEDDABLE` for
   what a full queue may drop; they arrive once, in order, as RECORD events.
5. A claim the host's game leaves unanswered at `end_tick` gets the default
   (granted when the host owns the body and nobody holds it). A guest's grab
   refused or crossed while unconfirmed is claimed once more, with the holder
   and the kinematic type the game gave it; a game that lets go of a grab calls
   `body_sync_coop_release`, also on a copy.
6. A peer's game record the game refuses: `body_sync_coop_refuse(coop, seat,
   reason)`.

## Use the seam without the adapter

1. `body_sync_create` per endpoint world: its seat, the session's seat count
   and tick rate, and the box and speeds every bound body stays within (a
   peer's pose outside them is refused, so give a margin past the level's
   bounds). Bind every moving body that both sides build with the same id
   (`body_sync_id_make(slot, generation)`), the same starting authority and
   the same number (0 for a body of the level). Set `character_category` to
   the Box3D category bits of this endpoint's own characters, so a LIGHT copy
   does not block them (the host's simulation moves it); the seam then owns
   those mask bits of a LIGHT copy's shapes and gives the masks back exactly
   when the body is local. Fold `body_sync_config_key(&config)` into coop's
   `build_key`, so a build with another tick rate, box or speed limit is
   refused at the handshake.
2. Each tick, in this order: `body_sync_receive_state` for what the session
   delivered, `body_sync_apply`,
   the game's actions, `b3World_Step`, the game's judging of the step's
   contacts, `body_sync_collect`, then for each seat
   `body_sync_write_state` until false (send each with
   `coop_session_send_state` and report the number with `body_sync_state_sent`),
   and the fates `body_sync_unresolved` asks for; then
   `coop_session_end_tick`.
3. Ownership rides in the state packets: the seam has no reliable records. The
   session's reliable lane is the game's own (its records, contact reports).
4. Grabs: `body_sync_claim` on the grabbing endpoint at once; the host reads
   `body_sync_poll_claim` and answers every polled claim with
   `body_sync_answer(sync, &claim, granted)`. A move that answers no claim (a
   rule takes a body back) is `body_sync_assign(sync, id, seat, hold)`. Throws:
   `body_sync_set_holder(id, 0)` then
   `body_sync_claim(id, BODY_SYNC_HOLD_UNTIL_SETTLED)`. Shapes of bound bodies
   need contact events on for the settled hold to see contacts.
5. Draw a body at its physics pose plus `body_sync_render_offset`: a copy is
   placed rather than driven past `max_speed`, and a take-over continues from
   the newest state; the offset keeps the drawn pose still through both and
   gives the move back over a few ticks. Physics never sees it.
6. Animation state and other small per-body data go in `body_sync_set_data`
   (8 bytes, local bodies) and read with `body_sync_data`, on a copy as of its
   playback time; flag bits stay for game state.
7. A body that becomes local continues its last owner's state, motion type
   included. When a seat leaves, its bodies come back to the host still naming
   their carrier: drop what that player carried by the game's own rule.
8. A FORMAT result means the peer's bytes broke the format: close that peer
   (`coop_session_kick` on the host).

## Add a scene and a stand target

A game's scenes are C data built by functions; it runs the stand's command line
with them from a target of its own:

```c
#include "features/body_sync/body_sync_stand.h"

static void build_lobby(body_sync_scene_t *s) {
    body_sync_scene_reset(s, "lobby");
    /* add the floor, props and player spawns with body_sync_scene_add */
}

static const body_sync_scene_entry_t scenes[] = {{"lobby", "the run's first room", build_lobby}};

int main(int argc, char **argv) { return body_sync_stand_main(argc, argv, scenes, 1); }
```

```cmake
add_executable(game_stand tools/game_stand.c)
target_link_libraries(game_stand PRIVATE body_sync_stand)
```

`body_sync_scene_validate` runs on every scene before a world is built, and a
refusal names the body. The drawing side reads `body_sync_stand_body` for one
endpoint each frame; `model_tag` is the game's to map.

For a window that draws the stand with the game's models, link `body_sync_view`
(added by `example/CMakeLists.txt` where the engine's window and renderer exist)
and call `body_sync_view_main(argc, argv, scenes, count, &drawer)` with a
`body_sync_view_drawer_t` whose `draw_body` draws one `body_sync_body_view_t`.
The library links no engine codec: the game's executable links its own
transcoder and mesh codec, or the engine's stubs as the example does:

```cmake
add_executable(game_stand_view EXCLUDE_FROM_ALL stand_view_main.c)
target_link_libraries(game_stand_view PRIVATE body_sync_view game_render nt_basisu_transcoder nt_meshwire)
```

## Verify

```powershell
node ai_studio/feature_testing/run.mjs
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "body_sync" --output-on-failure
node features/validate_contracts.mjs
```

## Uninstall

Remove the `add_subdirectory` of `features/body-sync` and the link to
`body_sync`; nothing else is installed.
