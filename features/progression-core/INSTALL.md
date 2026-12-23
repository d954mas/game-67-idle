# Progression Core Install

## Dependency: items-core (L2 -> L1)

`progression.h` includes `features/items/items.h` (the L2->L1 edge) and
`progression.c` prices, pays, and grants through
`items_can_pay_stacks`/`items_try_pay_stacks`/`items_try_stack_add`/
`items_stack_count`. **Every consumer that installs `progression-core` must
also install `items-core`** and add `ITEMS_CORE_INC` to its include path (see
`features/items-core/INSTALL.md`).

## Reasons

The checks run against `features/items/reason_tags.h` of `items-core`, whose closed
verb list already has `level_cost` and `loot`. An invalid reason from the caller is
refused by items at the payment, so `progression_level_up` returns false and
charges nothing.

## CMake wiring

Define the module path variables once (near `ENGINE_DIR`/`ITEMS_CORE_*`,
before the game's `add_executable`):

```cmake
set(PROGRESSION_CORE_DIR     "${GAME_REPO_ROOT}/features/progression-core")
set(PROGRESSION_CORE_INC     "${PROGRESSION_CORE_DIR}/include")
set(PROGRESSION_CORE_SRC     "${PROGRESSION_CORE_DIR}/src")
set(PROGRESSION_CORE_SCRIPTS "${PROGRESSION_CORE_DIR}/scripts")
```

Content codegen (writes into the game's OWN generated dir, not the module).
`--snapshot` is the catalog: tracks are authored in the game's Lua beside its
items and ride the Items Snapshot's `tracks` section, so this step must depend
on the snapshot the items codegen produces. `--state-schema` validates the
game-owned progression fragment and supplies the track-id storage bound:

```cmake
add_custom_command(
    OUTPUT "${GAME_SOURCE_GENERATED_DIR}/progression_tracks.gen.h" "${GAME_SOURCE_GENERATED_DIR}/progression_tracks.gen.c"
    COMMAND "${Python3_EXECUTABLE}" "${PROGRESSION_CORE_SCRIPTS}/generate_progression_tracks.py"
        --snapshot "<build>/generated/items-catalog/items.snapshot.json"
        --state-schema "<game>/state/progression.schema.json"
        --out-dir "${GAME_SOURCE_GENERATED_DIR}"
    DEPENDS "<build>/generated/items-catalog/items.snapshot.json"
        "<game>/state/progression.schema.json"
        "${PROGRESSION_CORE_SCRIPTS}/generate_progression_tracks.py")
```

Progression core (`target_sources`):

```cmake
target_sources(${GAME_TARGET} PRIVATE
    "${PROGRESSION_CORE_SRC}/progression.c"
)
```

Put both include paths ahead of the game's own `src`:

```cmake
target_include_directories(${GAME_TARGET} PRIVATE
    "${ITEMS_CORE_INC}" "${PROGRESSION_CORE_INC}"
    "${GAME_EVENTS_INC}" "${GAME_STATE_INC}"
    src ...)
```

The runtime also includes generated game-state/event headers, calls
`game_save_mark_dirty`, and logs through `nt_log`; install `game-state` and
`game-events` and link the engine logging target used by the host.

## Files the game owns

```text
<game>/design/items/*.lua                 # studio.tracks declarations, listed by items.lua.json
<game>/state/progression.schema.json      # tracks: map<string, {level, xp}>, no hooks
```

The save fragment comes from `features/game-state/scripts/generate_state.py
--fragment progression` over that schema. This module generates only the track
tables.

## Tests

The feature consumer's `cmake/GameTests.cmake` shows two tests: `test_progression`
links a hand-written track catalog instead of the generated one, and
`test_progression_curve` checks the generated tables. Any target that includes
`progression_tracks.gen.h` needs both `PROGRESSION_CORE_INC` and `ITEMS_CORE_INC`.
