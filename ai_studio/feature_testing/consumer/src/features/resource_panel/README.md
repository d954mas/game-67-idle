# resource_panel

## Purpose

A counter and bar HUD widget to copy into a game. It knows nothing about items or
progression: the game passes entries with getters, so any `int64_t (*)(void *)` works.
A game that already has `features/ui-kit` widgets for this does not need it.

## Public surface

`resource_panel.h` holds the contract. The game calls
`resource_panel_ui(ctx, entries, count)` once per frame.

- `RESOURCE_PANEL_COUNTER`: icon and an abbreviated number.
- `RESOURCE_PANEL_BAR`: icon, a filled track and the caption `Lv n  v/max` or `Lv n  MAX`.
  Without `level` the caption loses `Lv n`; without `max` the bar becomes a counter.
- Without `icon` a flat rectangle stands in, so no atlas is required.
- `label` is a `LocStr` that the game resolves. The widget's own captions are the
  `resource_panel.*` keys of the game's corpus.

The panel reads each getter once per frame and compares it with the last value, so many
small changes in one frame look like one. The shown number eases to the new value; the
first frame and a jump over a quarter of the maximum (for a counter, of its value but at
least of 1000) snap to it. A change tints the value or the bar's fill green or red; a
counter also scales through a render transform, which never moves the neighbours.

`resource_panel_anchor` gives an approximate position of an entry drawn this frame. For
the exact one, query `Clay_GetElementData` by the Clay id: `resource_panel/<entry.id>` for
a counter, `resource_panel/<entry.id>/bar` for a bar.

`src/ui/demo_hud.c` is the example. Its `DEMO_XP_PER_SEC` income is there to show the
count-up, and it keeps the save dirty; a real game drops it.

## Validation

Build the consumer's UI tests and run `node features/validate_contracts.mjs`.

## Compatibility

`feature.json.version` is exact SemVer. A copied game owns its revision.
Version `2.0.0` changed `resource_panel_entry_t.label` from `const char *` to `LocStr`;
a `1.x` game passes `loc_raw(...)` or its own key accessor.

## Extension points

Change the layout constants, colors and timings at the top of `resource_panel.c` in the
game's copy. Bring back only what helps every game.
