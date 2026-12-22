# State Contract

Load this when deciding fragment schemas, save/load behavior, DevAPI state
shape, generated state boundaries, dirty/autosave behavior, or migrations.

## Fragment Schema And Codegen

Each schema is version 2 and owns one fragment:

```json
{
  "schema_version": 2,
  "fragment": "game",
  "version": 1,
  "fields": {},
  "reserved": []
}
```

Fields are keyed by stable paths. There are no numeric field ids. Keep removed
paths in `reserved`; strings require `max_length`, and lists/maps require
`max_count`.

`u32` fields declare integer `default`, `min`, and `max` within
`0..4294967295`. They use `uint32_t` in C and an exact JSON number on the wire;
strings, fractions, negative values, and overflow are rejected. Other integers
and enums reject fractions too.

Do not put state with different owners into one fragment.

Schema v2 has one bounded aggregate extension: a fragment may declare one
top-level `list<Object>` whose object type declares exactly one nested
`list<Object>`. Both lists require `max_count` and a non-empty `order_by` over
canonical primitive fields. The generated state uses separate fixed pools;
the nested pool stores only an internal parent index, while JSON/DevAPI nests
children under their parent. The nested `max_count` is the budget for all
parents together, not for each. Every aggregate object field is required during
parse. Deeper recursion, heap-backed state, type reuse as a map, and multiple
aggregate roots are rejected. Removed fields remain in the owning fragment or
type `reserved` list.

An event declares `fields` (scalars plus `string`/`bytes`) and, when one value
repeats, `repeated`: a map of section name to member map. A section becomes a
fixed-size record struct, a caller-facing `...In` input struct, a `<name>` /
`<name>_count` pair on the payload, `<evt>_<name>_count` / `<name>_at`
accessors, and a `game_event_record_t` entry the renderer walks. Records carry
scalars and strings only; a member's string keeps the payload base as its
offset origin, so retaining an event by blind `memcpy` still reads. An empty
list is the legal zero-value case, not an error.

The generator requires `--schema` and accepts `--fragment` as an expected-id
check. Per fragment it emits `<id>_state.h`, `<id>_state.c`,
`<id>_state_schema.gen.h`, and `<id>_state_events.gen.{h,c}`. The generated
source owns `<id>_state` and `<id>_state_fragment`. Do not hand-edit generated
files. DevAPI dispatch is the hand-written, registry-based
`features/game-state/src/game_save_devapi.c`, not generated output.

## Save Envelope And Registry

One save contains every registered fragment:

```json
{
  "format": 1,
  "save_version": 1,
  "saved_at": 1720080000000,
  "save_seq": 42,
  "playtime_ms": "1250",
  "app": "template",
  "build": "0",
  "features": {
    "settings": { "v": 1 },
    "items": { "v": 1 },
    "progression": { "v": 1 },
    "game": { "v": 1 }
  }
}
```

Register all fragments before `game_save_init()`. Serialization and aggregate
DevAPI output follow registration order; the template registers `settings`,
`items`, `progression`, then `game` last. The shell injects each fragment's
`v`; fragment
`to_json()` output omits it. Unknown feature keys are retained as orphans and
round-tripped after registered fragments. `playtime_ms` is a nonnegative signed
64-bit active-play counter in milliseconds. JSON writes it as a decimal string
for exactness; NTGS writes it as an integer. Legacy envelopes without the key
load it as zero. It never accrues wall-clock or offline time.

## Storage And Load Lifecycle

`game_storage` uses logical slot names internally. Native saves use a temporary
file followed by replacement, retain a last-known-good backup, and quarantine
unreadable/corrupt saves. Web saves use `GAME_STORAGE_APP_ID`-scoped
`localStorage`, report persistence availability, and do not have a native
backup file.

`game_storage.c` owns only the public platform-neutral contract. Native file
I/O lives in `game_storage_backend_native.c`; browser policy lives in
`game_storage_backend_web.c`; direct DOM/localStorage calls live only in
`game_storage_web.c`. Consumers compile exactly one backend.

Load distinguishes absence from failure:

- absent save: reset all fragments, run new-game hooks, save, and report
  `FRESH`;
- valid save: load fragments independently and report `LOADED`;
- invalid primary with valid backup: recover and report `RECOVERED_BAK`;
- read/parse failure with a verified quarantine copy: reset and report
  `CORRUPT_RESET` without silently treating the save as absent;
- read/parse failure when quarantine cannot be verified: report `BLOCKED`,
  preserve both the disk slot and current live fragments, perform no writes,
  and pause autosave;
- newer envelope or known-fragment version: report `NEWER`, perform no writes,
  preserve current live fragments, and pause autosave.

A migration's output is unproven until a later session loads it. A load or
import that runs any document or fragment migration -- from the primary, from
the backup, or from an adopted cloud save -- first stores the exact stored
bytes it started from, before any transform is decoded, as the slot's
droppable pre-migration copy (native `<slot>.premigration`, web key
`<key>.premigration`). That session does not refresh the backup, and it marks
the save dirty so the migrated document is written. An existing copy is never
replaced: anything written after it came out of a migration no clean load has
proven.

The droppable copy is removed only by a load in a later session (after a new
`game_save_init`) that is `LOADED` with nothing to migrate and no fragment
reset, and only after that load has refreshed the backup. A reload inside the
session that migrated, such as DevAPI `state.load`, removes nothing.

A load that resets any fragment while it migrates, or while a droppable copy
exists, has lost data that later sessions will not notice: they load the
defaults cleanly. Such a load copies its bytes aside into at most two kept
copies that no load removes:

- `<slot>.premigration-kept` (web `<key>.premigration-kept`): written once, by
  the first such load, from the droppable copy when one exists (it predates the
  migration) or else from the load's own bytes. The droppable copy is then
  removed, since the kept copy holds it.
- `<slot>.premigration-latest`: the bytes of the most recent such load when
  they differ from the kept copy; each later incident replaces it.

If the kept copy cannot be written, saves still go on: holding them on a
persistent storage error would lose all new progress. The droppable copy is
then the best record left, so a small hold marker (`<slot>.premigration-hold`)
keeps every later load from removing it. The marker goes with that copy: when a
later incident writes the kept copy, when a new droppable copy replaces it, or
when a full store removes it.

When a save write fails with `QuotaExceededError`, `game_storage_write_save`
removes the droppable copy, then the latest, then the kept one, retrying after
each; the full shell writes through it. The text-only shell writes no copies
and saves through `game_storage_write_document`, which has no such fallback.
Other write failures leave every copy alone. Read a copy with `game_storage_read_premigration` for support or manual
recovery; the loader never restores one on its own.

An absent fragment resets independently. A fragment parse or migration failure
resets only that fragment and is recorded in the load result. Orphans survive
load/save. Public transform/export/import behavior is defined by the installed
`game_save.h` and `game_storage.h`.

UI code requests New Game but never mutates fragments or transient world state
directly. The game composition drains the request before update and after UI
render, then resets game-owned transient state when
`game_save_apply_pending_new_game()` reports success. The second boundary keeps
a request made during draw from being followed by a page-hide flush of the old
state.

## DevAPI

Runtime state is always compiled. The hand-written dispatch is compiled and
registered only with `GAME_DEVAPI_ENABLED` and exposes exactly:

```text
game.state.schema
game.state.get
game.state.set
game.state.patch
game.state.save
game.state.load
game.state.reset
```

State paths start with a fragment id. `get` with an empty path aggregates
registered fragments in order and includes `orphans` only when present.
`patch` is atomic within each fragment group; failure in one fragment does not
roll back or modify another. `save` and `load` use the fixed autosave slot and
accept no `key` or `doc` parameter. `reset` applies new-game semantics.
`game.state.schema` returns each normalized schema with ordered `fields` arrays;
the compatibility alias `document` equals `fragment`. Handler error codes are
limited to `bad_params` and `internal`; detail belongs in the error message.

The optional change callback is registered with
`game_save_register_devapi(callback, user)` and receives
`(change, fragment_id, user)`. Successful `set` and each successful fragment
group in `patch` emit `EDIT` with the owning fragment id after validation.
Load and reset emit `REPLACE` with a null fragment id.

## Dirty State, Migrations, And Actions

Validate a mutation on a copy, then replace the live fragment, so a failed one
changes nothing. Mark dirty only after a validated mutation reaches live state. Autosave runs at
a frame boundary with debounce and maximum-interval limits. Clear dirty only
after durable save; retain it after failure. Web builds synchronously flush on
visibility/pagehide events.

Per-fragment migrations transform a copy from vN to vN+1 before current-schema
parsing. They must not call domain actions or depend on network, wall-clock
time, live balance, or mutable external data; a constant a migration needs is
copied into it with its version. Each renamed, deleted, or moved field gets a
migration and a fixture. Moving shipped data between
fragments requires incrementing `GAME_SAVE_DOC_VERSION` and adding a
document-level migration over raw `features`. A clean break is valid only
before shipped saves and must explicitly accept data loss.

Generated state stores and serializes data. Gameplay rules belong in
hand-written domain actions, including uniqueness and ownership across objects;
gameplay and UI never write generated fields directly. Raw `game.state.*`
mutations are for debug/editor overrides, fixtures, and targeted tests; gameplay
and bots should prefer semantic actions.

Refer to an owned object by its id, never by its place in a list, and check that
the object still exists: an equipped item must be in the inventory.

## Tests

Tests never touch the player's real save. Cover a restart: save, initialize
again, load.
