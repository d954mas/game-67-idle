# UI Recipes

One recipe per recurring failure. Each names what to copy; adapt it to the
game's widget file.

## Input across transitions

- Gate world input with `nt_ui_wants_pointer(ctx, i)` / `nt_ui_wants_keyboard(ctx)`,
  read before `nt_ui_begin`. A HUD press must not also hit the world.
- A key or button held when a window opens or closes is ignored until it is
  released. The engine has no helper; keep one latch per game, not per window.
- A pointer resting on a control after a keyboard or gamepad action does not
  take focus back until it moves.
- Hit box equals the visual. Check with `ui.tree` geometry, not by eye.
- Prove with `ui_monkey.py --game <id>` (tab clicked twice, window over a
  half-built HUD, first touch after keyboard play).

## Transient messages

Toasts, reward popups, tutorial captions and first-use labels get fixed slots
when the HUD layout is designed: each kind has its own zone clear of the HUD
and of the other kinds, and a slot shows one message at a time. Do not add a
runtime placer that fits messages around the HUD; it hides layout mistakes and
behaves unpredictably. Capture every transient at once over the full HUD;
`window_layout_capture` cannot judge overlap.

## Layers

Order: world < world labels < HUD < scrim < window < toast. The engine modal
(`ui_kit_sheet_*`) dims everything below its z-band; `ui_kit_scrim` at zIndex 0
dims only layers below the panel, so live HUD text shows through it (see the
UI Lab `settings` and `upgrade` scenes). Decide per game which HUD stays
visible over windows; currencies usually do.

## Modal and close

- Sheet (`ui_kit_sheet_begin`): engine modal with backdrop, Esc and backdrop
  close. Declare it at root level, never inside a scroll or clip.
- Settings recipe: `ui_kit_scrim` + `nt_ui_block_pointer` + a kit panel that
  fits its content (UI Lab `scene_settings.c`). A slider inside a scroll inside
  a sheet trips a walker assert.
- Every window has a visible close, Esc, and a portrait-reachable close.
- On close, return focus to the control that opened the window, or a defined
  fallback when it is gone.
- `nt_ui_state` is owned by the window: clear its IDs on close, or all state on a
  full transition, unless keeping it is intended. Open, close and reopen in a loop
  and check that the used slots return to the same count. Raise slot limits only
  after ruling out leaked IDs.
- A drag that ends outside the panel does not close it.

## Grid of tiles

Clay has no wrap. Compute columns from the content width and tile pitch, then
emit rows. Define the last incomplete
row and the empty grid. Badges carry numbers; a tile has at most one short line.

## Tabs

`nt_ui_tabbar`; ui-kit has no tab look, so style it from kit looks in the game
widget file. Define which tab is focused on first entry and which one is
restored on return; keep each tab's scroll position.

## Scroll

Only where the lead allowed it and the window list says so. `nt_ui_scroll_*` or
`nt_ui_vlist_*` for long lists. Floating content inside a scroll or clip is cut to
its parent with `CLAY_CLIP_TO_ATTACHED_PARENT`, not a manual scissor; the engine's
`engine/ui/nt_ui_input.c` shows it for text, caret and selection. Keep the close button outside the scroll region.

## Tooltip and hover

`nt_ui_tooltip` is hover-only. When `ui_metrics().in_hand` is set, a hover-only
affordance becomes a visible button or a tap-to-inspect. `UI_KIT_IN_HAND=1`
forces the touch answer on a desktop.

## States

Each item shows normal, focused, selected, equipped, locked, cooling, maxed and
unaffordable distinctly, including the art, not only the plate (a dimmed disc
under a bright icon reads as ready). The UI Lab `upgrade` scene shows
affordable / unaffordable / locked / maxed cards. Async content shows loading
and keeps the selection when the list arrives.

## Text

- Fit with `ui_text_fit_width`; wrap text without spaces through the game's
  loc wrap.
- Test the longest locale, a 20-character player name and a CJK name in every
  window that shows player text; player text needs a font packed for it.
- Size counters for the widest value (max money, Level 99) so nothing reflows
  when a value grows.
- Russian copy writes `е`, never `ё`; the alphabet still declares `ё`.

## Readability over the world

HUD text and icons over the 3D world sit on a backing or carry an outline.
Run `ui_readability.py` on the brightest and the darkest world frames.

## Frame order and IDs

- Apply state changes from a click at the start of the next frame, not
  mid-frame (a mid-frame tab switch duplicates IDs).
- Never attach a floating element to a parent not declared this frame.
- A box reads zero on its first frame; do not decide layout from it.
- Repeated instances take `nt_ui_child_id`.

## Keyboard and gamepad

The engine has key ownership, text-field focus and `nt_ui_menu` navigation, but
no general focus navigation for windows. Do not invent one per game and do not
promise gamepad support for a window; report the need to the lead (an engine
change goes through an engine issue). Where a menu uses `nt_ui_menu`, every
control is reachable, Back closes one level, and focus returns on close.
