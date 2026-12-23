# Scenes Core Install

`scenes-core` is a reusable in-place L1 module.

## In-place wiring

A consumer resolves `GAME_REPO_ROOT`, then compiles:

```text
${GAME_REPO_ROOT}/features/scenes-core/src/scene_manager.c
```

and add this include directory before game-local feature paths:

```text
${GAME_REPO_ROOT}/features/scenes-core/include
```

The game owns `game_scenes.c/.h`, its static descriptors/instances, frame
loop calls, scene resources, render membership, and optional DevAPI adapter.
No files are copied from the module into the game.

For DevAPI builds, also compile `src/scene_manager_devapi.c`, include
`features/scenes/scene_manager_devapi.h`, and register the initialized manager.
Link the engine DevAPI host (`nt_devapi_default` plus the platform transport);
it provides `devapi/nt_devapi.h` and cJSON used by the optional adapter.
Treat a `false` registration result as startup failure; it means the command
registry rejected at least one method and may contain methods registered before
the failure. Call `nt_devapi_shutdown()` and do not reuse the partial registry.

## Host calls

The frame, in order:

1. `nt_window_poll`, DevAPI release, `nt_input_poll`;
2. `nt_resource_step` and materials;
3. `scene_manager_step(manager, frame_index, dt)` with a frame index that grows;
4. `scene_manager_update(manager, dt)`, then the remaining game reactions;
5. render systems draw only what belongs to visible scenes;
6. inside the UI frame: `scene_manager_build_ui`, then allowed global shell UI,
   then, while `scene_manager_input_gated()`, the full-screen pointer gate last.

At exit: stop DevAPI and scene consumers, `scene_manager_shutdown`,
`nt_resource_step`, then `nt_resource_shutdown`.

The game's part:

- **Input.** Every direct `nt_input` reader asks `scene_manager_can_process_input`,
  or is a named shell reader that respects `scene_manager_input_gated`. Escape
  goes to the open modal first and quits only when none takes it.
- **UI gate.** The gate stops only the pointer. A PASSIVE scene still declares its
  widgets, all disabled; `nt_ui_input` with `enabled=false` drops its own focus.
  Global shell widgets are disabled or left out while navigation is gated.
- **Rendering.** There is no draw callback. `on_show` and `on_hide` switch the
  scene's entities on and off, or render systems filter by the manager's queries.
  `keep_loaded` keeps the runtime, never the picture.
- **Closing a modal.** Its exit transition reports DONE only once the close
  animation has finished.

## Resources of a scene

- A pack in state READY is parsed and registered. That does not make every asset
  usable: `load_step` checks each mandatory handle with `nt_resource_is_ready`.
- An atlas needs two steps: wait for the atlas, then read its page handles and wait
  for the pages. `nt_atlas_page_count` asserts before the atlas is resolved.
- `nt_resource` has no per-asset release. A shared-pack scene destroys its runtime
  in `unload`; the textures stay. A scene that must free assets mounts its own pack
  in `load_begin` and unmounts it in `unload`.
- On native, `nt_resource_load_auto` reads the file at once, so a preload there can
  cost a frame.
- The engine holds 16 mounted packs, 2048 assets and 2048 requested handles by
  default.
