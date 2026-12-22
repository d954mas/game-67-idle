# Game UI Layout Reference

Read the sections needed for layout structure, retained UI state, clipping,
overflow, or responsive proof.

## Source Map

- Engine contract: `external/neotolis-engine/docs/spec/ui/nt-ui.md`.
- Widgets: `external/neotolis-engine/engine/ui/nt_ui*.{h,c}` and
  `external/neotolis-engine/examples/ui_showcase/`.
- Kit: `features/ui-kit/README.md` (surface, looks, presets),
  `INSTALL.md` (sizing, safe area, binding), UI Lab scenes in
  `example/native/src/scenes/` mapped by `example/native/SCENES.md`.
- Current game: find its UI runtime and widget file (`git grep -l nt_ui_begin`
  in the game's `src/`), its `tests/`, `devapi/`, `design/knowledge/` and
  `design/ui_window_contracts.json`.
- Proof: `ai_studio/runtime_automation/README.md`, `pixel_health.py`,
  `ui_readability.py`, `ui_monkey.py`, `responsive_viewports.py`
  (QCLR_002 matrix, `--portal` reserved zones).
- Also load `nt-runtime-automation` for DevAPI/screenshots/`ui.tree`, and
  `ai_studio/quality/README.md` when choosing acceptance rules.

## Capability Inventory

- Layout: `CLAY_SIZING_*`, direction, gaps, alignment, padding, fixed/grow/fit,
  `nt_ui_scale`, `STRETCH`, `LETTERBOX`, `CROP`, `EXPAND`. No wrap: grids
  compute their own columns.
- Floating/clipping: `CLAY_ATTACH_TO_PARENT`,
  `CLAY_CLIP_TO_ATTACHED_PARENT`, `.clip`, `clipTo`, scroll clipping.
- Overlays: `nt_ui_modal_*`, `nt_ui_popup`, dropdown, `nt_ui_tooltip`
  (hover only), context menu, `nt_ui_menu` (keyboard navigation);
  kit `ui_kit_sheet_*`, `ui_kit_dialog_*`, `ui_kit_scrim`.
- Lists: `nt_ui_scroll_begin/end`, `nt_ui_vlist_begin/end`, scrollbar and
  scenario-specific scroll state.
- Retained state: `nt_ui_state`, `nt_ui_state_clear` / `_clear_all`, used
  slots, close ownership, and whether capacity or lifetime is the real problem.
- Widgets: button, panel, image, label, checkbox/radio/toggle,
  slider/progress, input text, `nt_ui_tabbar`, rich text.
- Input: stable IDs, `nt_ui_child_id`, `ui.tree`, `ui.click`, `nt_ui_events`,
  pointer capture, `nt_ui_wants_pointer` / `nt_ui_wants_keyboard`, modal
  gating; distinguish 2D UI from raycast-driven 3D UI.

Floating content can clip to its attached parent. Before adding a manual
scissor, inspect `external/neotolis-engine/engine/ui/nt_ui_input.c`: clipped
non-floating content plus floating text/caret/selection using
`CLAY_CLIP_TO_ATTACHED_PARENT`.

## Implementation Contract

- Keep layout Y-up; convert platform/capture coordinates only at boundaries.
- Use packed real fonts through the engine text stack.
- Treat `nt_ui_state` as owned view/interaction state. Clear owned IDs on
  close, or all state on a full transition, unless survival is intentional.
  Raise slot/probe limits only after an ID/lifetime audit.
- Prefer semantic IDs and state assertions over coordinate-only bots.
- Inspect `ui.tree` and the matching UI Lab scene before tuning broken
  geometry.
- Sizing and safe area are owned by `features/ui-kit/INSTALL.md` (sections 5
  and the web safe-area note); window layout and scroll policy by
  [`window_layout_contract.md`](../../../../ai_studio/runtime_automation/window_layout_contract.md).

## Window Composition Check

The game owns `design/ui_window_contracts.json`: one entry per window with a
stable semantic root ID (`/window` for new windows), source draw function and
scene or DevAPI open commands. Schema, defaults and the settings rule live in
[`window_layout_contract.md`](../../../../ai_studio/runtime_automation/window_layout_contract.md).

Per edit, run the static scan (no build needed) and read your game's lines:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/window_layout_contract.py --studio-root .
```

It reports missing contracts, undeclared windows and undeclared scrolls.

For full game acceptance, after a native DevAPI build run:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/window_layout_capture.py --game <game-id>
```

This command checks the whole game; it has no per-window filter. It opens each
declared window in portrait and landscape, checks modal scene coverage,
composition, clipping and scroll behavior, and saves screenshots. It cannot
judge overlap, readability, density or touch-target quality, so inspect both
captures and exercise the controls.

## Targeted Verification

- For changed layout math, UI state, or helpers, run the relevant native test.
- For retained state, loop open/close/reopen and check the intended slot baseline.
- Capture affected layouts on desktop and phone with a game-local responsive
  DevAPI scenario or `responsive_viewports.py`; inspect images and exercise
  the controls.
- Use `ui.tree` for geometry/hit IDs, `pixel_health.py` for blank/flat captures,
  `ui_readability.py` for text over the world, `ui_monkey.py` for transitions.
