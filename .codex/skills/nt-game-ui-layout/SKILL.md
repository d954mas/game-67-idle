---
name: nt-game-ui-layout
description: "Build or fix game HUDs, screens, menus, and responsive layouts using existing engine widgets. Skip copy-only and asset-only changes."
---

# NT Game UI Layout

Build the requested UI change on the Studio UI stack, prove it in the running
game, and keep the window list current.

## Stack

1. Engine `nt_ui` (Clay layout, modal, scroll, tabbar, tooltip, menu, state):
   `external/neotolis-engine/docs/spec/ui/nt-ui.md`, `engine/ui/nt_ui*.h`.
2. `features/ui-kit`: tokens, theme, metrics, looks (`ui_kit_look_*`,
   `ui_kit_*_begin_styled`, `ui_kit_lifted_*`), composites (`ui_kit_sheet_*`,
   `ui_kit_scrim`, `ui_kit_close_button`, `ui_kit_*_row`, `ui_kit_counter`),
   `ui_text_fit_width`, glyphs. Worked screens: UI Lab
   `features/ui-kit/example/native/src/scenes/scene_*.c`, mapped in
   `example/native/SCENES.md`. Sizing and safe area: `features/ui-kit/INSTALL.md`.
3. The game's own widget file; in sibling games look for `ui_widgets.h`, `widgets.h`
   or `hud_style.h` under `games/private/*/src/` (Git and plain `rg` skip that folder).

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
  list); some games add stricter ones (no scroll at all, icon-first tiles).
- One composition scales across every size and orientation the game supports; a
  PC-only game has no portrait. Never fix a failing size with a size- or
  device-specific branch. `portrait`/`in_hand` may change arrangement only, with the
  reason as `adaptive` in the window list.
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

1. Play a scenario that opens the window and takes a picture; add one if none does.
   For a list or grid also picture it empty and full. If it buys, saves or deletes,
   `assert` in the scenario that Back changed nothing and a double press acted once.
   Rules and commands: `AGENTS.md`, "Fast Iteration".
2. Read the `window list:` lines the run ends with and fix what they name. Keep
   `design/ui_window_contracts.json` complete, and create it if the game has none:
   `ai_studio/runtime_automation/README.md#the-window-list`.
3. Open the picture. No script judges overlap, readability or crowding.

A window made for more than one size or orientation, and any change to the root
layout, HUD shell, scaling or safe area, also needs `responsive_viewports.py` with
`--scenario <file.py>:<function>` that reaches the changed screen (without it you get
the first screen): `ai_studio/runtime_automation/README.md#responsive-viewport-evidence`.
If the game does not accept `--window-size`, all pictures come out one size: report the
sizes as unverified.
