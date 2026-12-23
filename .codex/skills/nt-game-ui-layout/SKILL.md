---
name: nt-game-ui-layout
description: "Build or fix game HUDs, screens, menus, and responsive layouts using existing engine widgets. Skip copy-only and asset-only changes."
---

# NT Game UI Layout

Build the requested UI change on the Studio UI stack, prove it in the running
game, and keep the window contract current.

## Stack

1. Engine `nt_ui` (Clay layout, modal, scroll, tabbar, tooltip, menu, state):
   `external/neotolis-engine/docs/spec/ui/nt-ui.md`, `engine/ui/nt_ui*.h`.
2. `features/ui-kit`: tokens, theme, metrics, looks (`ui_kit_look_*`,
   `ui_kit_*_begin_styled`, `ui_kit_lifted_*`), composites (`ui_kit_sheet_*`,
   `ui_kit_scrim`, `ui_kit_close_button`, `ui_kit_*_row`, `ui_kit_counter`),
   `ui_text_fit_width`, glyphs. Worked screens: UI Lab
   `features/ui-kit/example/native/src/scenes/scene_*.c`, mapped in
   `example/native/SCENES.md`. Sizing and safe area: `features/ui-kit/INSTALL.md`.
3. The game's own widget file, built from kit looks (find a sibling game's
   with `git grep -l ui_kit_look` under `games/`).

Copy from a UI Lab scene or a sibling game before writing a new widget. A
widget a second game would use unchanged belongs in ui-kit; propose the move.
If the game's current UI bypasses `nt_ui`/ui-kit (sprite- or shape-drawn
windows), do not extend that code: report it to the lead.

## Lead's rules

- Build screens yourself in the running game, new ones and prototypes too. The lead
  alone decides when a screen goes through Claude Design: do not propose it or wait
  for it. When the lead asks for it, prepare a brief from
  [`references/screen-brief.md`](references/screen-brief.md) plus game screenshots on
  an Artifact page, and build after the lead sends the chosen design.
- Read the game's own UI rules first (`design/knowledge/`, its window
  contract); some games add stricter ones (no scroll at all, icon-first tiles).
- One composition scales across every size and orientation the game supports; a
  PC-only game needs no portrait here or in the checks below. Never fix a
  failing size with a size- or device-specific branch. `portrait`/`in_hand`
  may change arrangement only, with the reason in the window contract.
- No window scrolls by default; only the lead allows it, window by window. Make the
  content fit. When it cannot without becoming cramped, show the lead the window and
  ask; after the yes, record it as `scroll` in the game's window list. The ui-kit
  dialog body scrolls by itself when content outgrows the safe area: that counts.
- HUD stays inside `ui_metrics()` safe insets and out of portal reserved zones
  (Poki Pill, top-left); one inset conversion, no guessed device margins.
- UI icons: ui-kit glyphs, CC0/MIT/ISC sets, or `nt-asset-image-generation`. CC-BY and
  agent-drawn SVG only with the lead's explicit permission for that game or
  icon set; record it in the asset provenance. One symbol, one meaning; an
  action icon shows the action.
- Kit parts of one window (frame, header, close, buttons) share one look.

## Behaviour every window meets

- Moving focus or hover never commits; focus, preview, selected and equipped
  states stay distinguishable when they coincide.
- Back/Esc/close cancels or closes the top layer; it never confirms, deletes or
  drops unsaved changes. Irreversible actions need a confirmation (safe option
  focused) or a hold.
- Empty, locked, loading and error states say why and what to do next.
- Input pressed before a window opens or closes acts only after release; a
  pointer the UI owns never reaches the world.
- Counters and labels are sized for the widest value and the longest locale.
- HUD text over the 3D world has a backing or outline.

How-to for each: [`references/recipes.md`](references/recipes.md).

## Verify

Per edit:

1. The smallest native test for changed logic.
2. Screenshots of the changed surface in each supported orientation (desktop size
   included); check density, not only fit.
3. State matrix for a list or grid window: 0, 1, typical and maximum items,
   removing an item while it is open, and a double press. Capture each case.
4. One scripted path through the window by DevAPI: open, act, open a nested
   window, close it, Back. Assert where focus and selection end and what was
   saved.
5. The static contract scan; read your game's lines:
   `node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/window_layout_contract.py --studio-root .`

For acceptance or shared layout changes, build the native DevAPI preset and run

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/window_layout_capture.py --game <game-id>
```

It opens every declared window of the game in portrait and landscape, checks
composition, clipping and scroll, and saves screenshots. It cannot judge overlap,
readability, density or touch-target size: look at both captures and use the
controls. From the same folder: `ui_monkey.py` for transitions, `ui_readability.py`
for text over the world, `responsive_viewports.py --portal <target>` for HUD.

After a local change, check only the affected surface at the sizes that can break.
After a change to the root layout, HUD shell, scaling or safe area, run
`responsive_viewports.py` with its full default set: 4:3, 16:9 and tall phone
19.5:9, each in portrait and landscape.

Keep `design/ui_window_contracts.json` complete as windows change: one line per
window with its ID (`/window` at the end for new ones), what it is for, and any
scroll the lead allowed. A scenario opens the window and compares the screen with the list:
`ai_studio/runtime_automation/README.md#the-window-list`. Report evidence paths and
what stayed unverified.
