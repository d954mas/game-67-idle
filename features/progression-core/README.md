# progression-core

## Purpose

Tracks: named level and XP meters. A track is authored in the game's Lua beside its
items (`studio.tracks`), baked into const tables by
`scripts/generate_progression_tracks.py`, and paid through `features/items-core`.
The module has no UI and no DevAPI commands of its own: its save fragment is
reachable through `game.state.*`.

## Public surface

`include/features/progression/progression.h`, the generated
`progression_tracks.gen.{h,c}` and the generator command in `feature.json`.

## Three modes (one axis: `mode` in the catalog)

- **`manual`** — priced in items; `progression_level_up(track, reason)` pays the
  step from the bound scope on call. Does NOT tick.
- **`auto`** — priced in items; `progression_update()` (the frame tick) buys
  levels while the scope can afford them.
- **`threshold`** — priced in the track's own accumulator
  (`progression_add_xp(track, n, reason)`); `progression_update()` auto-levels
  while the accumulator covers the step.

Every payment is atomic and ordered: check, then allocate the track's save
record, then pay. Paying first would burn the resources whenever the tracks map
is full — a level nobody received, for currency nobody can get back.

Successful `manual`, `auto`, and `threshold` level changes emit
`progression.levelup` with `track`, `mode`, `reason`, `old_level`, and
`new_level`, plus the price in the form the mode actually pays in: `manual`/`auto`
fill `cost[]` (`def_id`, `amount`, `before`) and leave `xp_cost`/`xp_before` zero,
`threshold` does the reverse — its accumulator is not an item, and there is only
ever one of it. Additional fact events cover non-levelup mutations:
`progression.xp_added`, `progression.level_set`, and `progression.reset`.

## Where the numbers come from

Tracks are authored in the same Lua as items, in the neighbouring `studio.tracks`
space (`features/items-core/README.md`), and reach this module through the
`tracks` section of the Items Snapshot. `scripts/generate_progression_tracks.py`
bakes each track into const tables: `progression_step_t steps[]` (one per level
the track can reach), an exact column table, a fractional one, or neither.

Two level bases meet here and are converted once, in the generator. Authoring is
1-based: row 1 is the un-upgraded state and carries the track's zero
contribution. The runtime is 0-based: `steps[L]` is the step that leaves level
L, so `max_level == len(rows) - 1`.

The column dictionary is one per game — `PROGRESSION_VALUE_<COLUMN>` is a single
index space — but a column belongs to the track kinds that declare it through
`required_for_tracks`, so kinds with different column sets coexist. A field that
names only item kinds is an item column and never enters the dictionary, whatever
its name; the two spaces name their kinds independently. A row is the full
dictionary wide, and the slots a track does not own hold a zero indistinguishable
from an authored one; `owned_values` is what tells them apart, and a read of an
unowned column traps rather than answering that zero. The mask is 64 bits, which
is also the cap on how many columns a game may declare.

Each step carries exactly one price, decided by the track's mode. `manual` and
`auto` fill `cost[]` -- a list of `{def_id, amount}`, so a level priced in coins
and wood is one step, not a special case. `threshold` fills `xp_cost`, a single
number, because a track's own accumulator is not an item and there is only ever
one of it.

A step may also grant items on being reached. The runtime pays and grants
through the bound payment scope; grants land in its first container, so a level
hands items back into the containers it charged.

## The tick gives the frame back

`progression_update()` resolves every auto/threshold track. An auto track buys
levels on its own, so a level that hands back at least what it charged of the
same resource would never stop buying -- that shape is rejected at authoring
time, in the evaluator and again at the Snapshot boundary. The runtime keeps
`PROGRESSION_MAX_LEVELUPS_PER_TRACK = 64` as the backstop against a
nearly-self-paying curve: hitting it logs `nt_log_warn` and drops the rest of
that track's levels for the frame. The frame always returns.

## Lazy allocation

A track with no save record reads as level 0 / xp 0
(`progression_level`/`progression_xp_current` on an absent record are 0,
never a crash). A record is allocated ONLY right before the first real
mutation (`level_up`/`add_xp`/`set_level`, or the first level-up inside
`progression_update()`) — a tick over an `auto` track nobody can afford or an
empty `threshold` track does NOT create a record.

## Three laws worth keeping

- **A track stores only its own contribution; the base lives where the thing it
  affects lives.** Population in a live game is touched by six nodes; a base per
  node would be the same number written six times, wrong five of them.
- **Row 1 carries the zero contribution.** The authoring form makes you write
  that row, so say what it means: it is the un-upgraded state, not level one of
  the effect. Left unsaid, authors put the base there and every reader adds it
  twice.
- **`progression_set_level` does not run grants.** A jump from 0 to 5 skips five
  levels' worth of them. DevAPI and tests move levels through exactly this call,
  so a grant is not something a save can be nudged into.

## Reasons

Every mutation takes a `verb:subject` reason. A spend passes it to items, which
checks the verb. The module writes three reasons itself: `level_cost:auto` and
`level_cost:threshold` for a level bought by the tick, and `loot:levelup` for the
items a level grants.

## `set_level` vs `reset` — different primitives

- `progression_set_level(track, level, reason)` — clamps to `[0,
  max_level]`, leaves xp untouched. For a prologue ("start this hero at
  level 5"). On a `threshold` track that is not the whole story: the xp it
  leaves in place is still spendable, so the next `progression_update()` buys
  back every level that xp covers. Lowering a threshold track means
  `progression_reset` (level AND xp) or accepting the walk-back.
- `progression_reset(track, reason)` — level=0 AND internal xp=0 (only
  `threshold` meaningfully has xp; `manual`/`auto` xp is the ignored
  default). Does NOT touch the payment scope — a full currency prestige is game
  composition (`progression_reset` + the game's own items call), not
  something progression does on its own (progression never owns the containers,
  only reads and spends them).

There is no `level_down`.

## Saved state

The game's `state/progression.schema.json` holds a map from track id to
`{ level, xp }`. `xp` matters only for `threshold` tracks. The fragment has no
hooks: an empty map is a correct new game, and a game that wants a stronger start
calls `progression_set_level` from its own code.

The generator takes the limits from that schema: the length of a track id, the
number of tracks and the highest level. A catalog past them fails the build.

A saved record of a track that is no longer declared is ignored. The levels in it
are lost for play, so the release receipt of `items-core` guards track ids: a
removed or renamed one fails `validate` until it is moved to `reserved`.

## Validation

```powershell
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R test_progression --output-on-failure
```

## Extension points

Extend through game-owned catalogs, generated curves, state fragments, and
composition; fork explicitly for different core semantics.
