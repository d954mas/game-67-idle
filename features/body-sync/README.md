# Body sync

## Purpose

Co-op physics on Box3D, without any game in it. Three parts:

- **The seam** (`body_sync`) turns one endpoint's bodies into bytes and applies
  bytes to them. Bodies carry a network id with a generation, an owner (the seat
  that simulates them) with an epoch, an optional holder and a few state bits. The
  seam knows no transport.
- **The adapter** (`body_sync_coop`) is the only glue between a `coop-net` session
  and the seam. It opens the session, makes a guest's seam at the host's WELCOME,
  holds back states and records until the host's baseline is in the guest's world,
  sends spawns, unbinds and character bindings, keeps one ordered record queue per
  seat, and paces the state packets.
- **The stand** (`body_sync_stand`) runs a host and up to three guests in one
  process over `net_link_sim`. A text scenario schedules actions and network
  conditions. A run writes metrics as JSON and checks invariants at its end.

The game decides what may be grabbed and who wins a dispute.

## Public surface

| Header | What it gives |
|---|---|
| `body_sync.h` | The seam: create, bind, authority, holders, contact reports, the tick, what is drawn |
| `body_sync_coop.h` | The adapter: events, claims, spawns, game records |
| `body_sync_types.h` | The seam's plain types, without Box3D |
| `body_sync_table.h` | A late joiner's table as bytes, and its check |
| `body_sync_cues.h` | Ids for one-shot events (target `body_sync_cues`) |
| `body_sync_scene.h` | Scenes as C data, the catalog and its lookup |
| `body_sync_scenario.h` | The scenario grammar and its parser |
| `body_sync_metrics.h` | What each metric measures, and its name |
| `body_sync_stand.h` | The stand, its host rules and the view a drawer walks |

The headers are the contract. The comments at the top of `src/sync_*.h` hold the
rules and constants of each part. This file holds what spans several of them.

## The real seam

Six parts decide, and none includes Box3D: `sync_codec` (record layout),
`sync_sender` (priorities, budget, acknowledgements), `sync_receiver` (the newest
record per body), `sync_playback` (where a copy is drawn), `sync_policy` (when a
flight ends) and `sync_authority` (ownership). The shell `src/body_sync_real.c`
reads bodies, asks the parts and moves bodies as they say.

**What two endpoints share.** The layout of state records (`SYNC_PROTOCOL`), the
layout of the late joiner's table (`BODY_SYNC_TABLE_VERSION`), `tick_hz`, the
authority mode, the box, `max_speed` and `max_spin`. `body_sync_config_key` mixes all
of them into coop's `build_key`, so builds that differ are refused at the handshake
with BUILD. The adapter does this and adds its own `SYNC_COOP_WIRE_VERSION`.

`test_body_sync_wire_format` guards each layout by a digest in
`tests/goldens/wire_format.golden`. After a layout change, raise the constant the
test names, re-record with
`GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R wire_format` and drop the old
key.

**Generations.** The wire carries four bits of the generation. So on the host
`body_sync_bind` refuses (TAKEN) a generation equal modulo 16 to one it unbound from
that slot within `sync_policy_rebind_ticks` (66 ticks at 60 Hz). On TAKEN bind the
slot's next generation, or another free slot. A pool that raises the generation on
every reuse never meets this.

**What travels.** A guest sends what it simulates as precise records with
velocities, because the host may take any of it back at any tick. The host sends each
guest every body that guest does not simulate: positions on a coarser grid, no
velocities. Another guest's body goes out as the host's own world plays it, so a
guest has one clock, the host's. A resting body goes out as a precise pose, and
again every 2 s. Every record carries the whole block (motion type, locks, flags,
hold, holder), so a lost packet needs no repair.

**Budget.** 1000 bytes a packet by default (`state_budget`). `body_sync_create`
refuses a budget without room for one widest record per seat and one more: the bound
on how long a body can go unsent needs it. The rule assumes one character a seat; a
game with more sets a budget with room for them. Pass `body_sync_write_state` the
capacity `coop_session_state_max` reports.

**Packet fates.** The seam needs `body_sync_unresolved` and `body_sync_resolve`.
Without them nothing is ever acknowledged, and 200 sleeping bodies cost about 1 KB a
tick for ever.

One seam takes a few megabytes, all at create.

## Playback

A copy is drawn a fixed 0.1 s behind its owner, from a buffer of what the owner sent.
A late or reordered packet within that delay changes nothing drawn.

- Playback never goes back and never runs past the newest sample: it waits there. A
  body starved for 0.133 s freezes until its next state.
- More than a second behind, playback jumps forward, and the render offset hides the
  move.
- On a guest every copy is kinematic, driven to the playback pose. On the host, a
  body its guest simulates dynamically is a dynamic copy with the owner's velocity and
  a bounded correction, so it pushes and is pushed. While it corrects, it can run up
  to about 20 % faster than its owner.
- A copy is never driven faster than `max_speed` or `max_spin`. A pose it cannot reach
  in one step is a placement. A placement inside a body this side simulates waits
  until the pose is clear, 60 ticks at most (`SYNC_PLACE_WAIT_TICKS`).
- Draw a body at its physics pose plus `body_sync_render_offset`. Placements and
  take-overs go into that offset, which glides out by one law; past 5 m the body
  is seen to jump.
- A guest's thrown body near the host's bodies never moves faster than its owner's
  did, and goes on under its own motion when its states stop. After a long cut it
  meets whatever is in its way.

A game judges the reach of a claim at the claimant's tick. The host's copy of her
character is late by one way plus the delay; the stand allows 1 m for it
(`STAND_CLAIM_SLACK_M`).

## Authority

The host owns every free body. A guest owns what she claims and the host grants: a
body in her hand (`BODY_SYNC_HOLD_UNTIL_RELEASE`), its flight after she lets go
(`BODY_SYNC_HOLD_UNTIL_SETTLED`), and what her character pushes by touch
(`body_sync_claim_touched`). Everything else she sees through playback.

- **Epochs.** Every record names an owner and an epoch, and a guest's record also an
  intent: claim, release or cancel. Every move the host makes grows the epoch, so
  whatever belongs to an older ownership is dropped. A lost packet needs no resend: the
  next record says it again. There are no reliable ownership records.
- **A claim** takes effect on the claimant at once. The host polls it with
  `body_sync_poll_claim` and answers with `body_sync_answer`. There is no time limit:
  an unanswered claim waits for ever. `UNKNOWN` means another move overtook it; drop the
  event. A claim that crosses another move of the body is lost, and a caller still
  holding the grab claims again.
- **Touch.** A guest marks loose things with `body_sync_set_touchable`. Before her
  step, every marked copy her moving character is about to meet becomes hers, a whole
  pile in contact at once, so it answers her push without a round trip. A throw takes
  nothing by touch.
- **A flight ends** and goes back to the host at its first contact with a body that is
  neither static nor simulated by its owner, at rest, or after 10 s. A pile taken by
  touch passes other players' characters and touchable things, and each box returns as
  it rests. Ending flights only at rest was measured and rejected: a third of the struck
  tables then moved less than half as far as in a solo world.
- **Motion type** follows the hold, never the last owner: held is kinematic, anything
  else has its base type. Change the base with `body_sync_set_base_motion`.
- **A leaving guest** hands her bodies back from her newest state.

**Contact reports.** The owner of a body judges its contacts. A guest reports one with
the epoch from `body_sync_contact_epoch`, and the host checks it with
`body_sync_check_contact`. The host accepts reports for one second after an ownership
ended. The seam judges no geometry and no effect, and one physical contact can be
reported by the old and the new owner. So the game makes effects idempotent per target:
a broken body is gone, a felled one carries a flag.

## Cues

A cue is a one-shot event, such as the sound and spark of a hit. State that must survive
loss travels as state; a cue is only played. `body_sync_cues.h` gives each cue an id and
tells every endpoint whether to play it.

- The endpoint where it happens plays the cue at once and sends its id with the intent.
- When the host accepts the intent, it relays the same id to every guest, stamped with
  the host's tick. The origin never plays its own cue twice.
- Another endpoint holds the cue until its picture of the origin reaches the cue's tick,
  so sound and picture agree.
- A refused intent relays nothing.
- When a seat joins again or leaves, call `body_sync_cues_reset` and drop the intents of
  that seat you have not judged yet.

## Running the stand

```powershell
node ai_studio/feature_testing/run.mjs
ai_studio/feature_testing/consumer/build/feature-verify/_body_sync/body_sync_stand.exe features/body-sync/scenarios/two_walk.scn --out two_walk.json
```

`body_sync_stand <scenario> [--seed N] [--net rough] [--out metrics.json] [--capture
packets.nlcp] [--no-series] [--quiet]`

It exits 0 when every check passed, 1 when one failed and 2 when the run was refused.
`--list-scenes` names the scenes. `--net rough` gives every guest path at least 150 ms
round trip, 10 % loss and 10 % reordering. coop-net's `coop_capture_report` reads a
capture.

One scenario with one seed on one build gives byte-equal metrics. A run ends at its
`end`, or once every world has rested for 0.5 s after the last action, or when `settle`
has passed.

## Scenario format

The full grammar is in `body_sync_scenario.h`. `scenarios/` has an example for most
situations: disputed grabs, cuts, stalls, throws between guests, joins and leaves.

**Join.** A guest that joins gets a new link, world and seam. The host sends its table as
a coop baseline: every bound body with its owner, epoch, hold, holder, flags, base type,
pose and velocities. The guest checks the whole table before it applies any of it, and a
bind that still fails undoes everything. A guest without a table after 10 s stays away.
The host keeps a departed guest's seat, so a player who comes back finds it.

**`expect pace` and `expect moved … solo`** compare with a reference: the same scenario on
the host's world alone, every player local, no network. A walk may lag the reference by at
most 0.2 m, taken L ticks earlier. L is what the network may hold back: two of the slowest
one-way paths, the playback delay and the longest cut, stall or deaf spell. The other
players' actions may themselves reach her up to L ticks late, so the reference is repeated
with every such delay, and the walk has to keep pace with one of them. A `solo` margin is
derived from what the sync may change, never measured.

## The viewer

`example/` shows the stand in an engine window, on debug shapes. The feature consumer has
the target `body_sync_stand_view`, outside the default build.

`body_sync_stand_view <scenario> [--view host|g1|g2|g3] [--ghost] [--seed N] [--rough] [--net
compact|full] [--frames N] [--size WxH] [--camera ex,ey,ez,tx,ty,tz[,fov]] [--record file.mp4]
[--shot file.png] [--shot-tick N] [--hash-every N]`

- `--ghost` draws the host's bodies as red outlines over a guest's view.
- Space pauses, V changes the view, N the network overlay, R restarts, Esc quits.
- Green is simulated here, blue a copy, yellow carried, magenta flying, orange knocked
  down; darker means asleep.
- Exit codes: 0 passed, 1 a check failed, 2 refused, 3 a recording or shot was not
  written, 4 the run was cut short.
- `--record` writes one frame per tick, whatever the machine's speed. Keep recordings
  outside the repository.

A game draws the same views with its own models: it links `body_sync_view` and calls
`body_sync_view_main` with its scenes and a `body_sync_view_drawer_t`
(`example/stand_view.h`).

## Metrics

`body_sync_metrics.h` defines every metric. Two are easy to misread:

- **Divergence** includes the copy's latency. A body moving at `v` diverges by `v` times
  the delay, however good the sync is. `lag_divergence` and `path_error` take the delay
  out.
- **The lag-aligned gap** (`aligned_gap`) compares a copy with what its owner drew at the
  owner tick the copy shows. Its bound is 10.5 m: a copy's physics lies within 2 m of its
  owner's (`SYNC_CORRECT_PLACE_M`), a step adds at most one tick of travel (1.67 m at
  100 m/s), the copy's render offset at most those two again, and the owner's own offset
  3.1 m, the largest seen in the random sweep.

A check of a metric with no sample fails.

## Invariants

Every run is judged by six invariants (`src/stand_invariants.h`): finite poses, one owner
per body, copies at rest on their owner's pose, no frozen copy, the block agreeing with the
host's, and every effect applied exactly once. A scenario adds its `expect` lines.

Every scenario runs twice: on its own paths (`test_body_sync_scn_<name>`) and on the rough
network (`test_body_sync_rough_scn_<name>`). On the rough network only the invariants
decide, because the scenario's bounds were derived for its own paths.

## Validation

```powershell
node ai_studio/feature_testing/run.mjs
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "body_sync" -L core --output-on-failure
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "body_sync" -L slow --output-on-failure
```

## Fuzzing

`tests/fuzz/` has a libFuzzer harness for every parser of a peer's bytes: a CMake project
of its own for clang on Linux (WSL works). It refuses a `CMAKE_BUILD_TYPE`, which would
drop the asserts. With `FUZZ_SEED_DIR` set, a harness writes seed packets and exits.

```sh
cmake -S features/body-sync/tests/fuzz -B ~/g67-fuzz/body-sync -G Ninja -DCMAKE_C_COMPILER=clang
cmake --build ~/g67-fuzz/body-sync
mkdir -p corpus/fuzz_sync_packet
FUZZ_SEED_DIR=corpus/fuzz_sync_packet ~/g67-fuzz/body-sync/fuzz_sync_packet
~/g67-fuzz/body-sync/fuzz_sync_packet -max_total_time=600 -rss_limit_mb=2048 corpus/fuzz_sync_packet
```

## Extension points

A game adds scenes as `body_sync_scene_entry_t` entries and runs the stand with them
through `body_sync_stand_main` from its own target. A scene with a catalog name replaces
the catalog's. The drawer maps `model_tag` to the game's models.
