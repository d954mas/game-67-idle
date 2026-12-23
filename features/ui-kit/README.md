# UI Kit

## Purpose

The rule that decides how large the interface is, the art that draws it, the styles
that colour it, and the widgets a screen is built from. A new game starts with an
interface that is readable in a hand and looks like the studio's.

**Sizing.** The short edge of the available area, after safe-area insets, fits the
sheet's reference in authored units (`ref_short`). Text, hits, spacing and panels are
shares of that area, so the interface owns the same fraction of any window, and
rotating a device changes nothing. There is no minimum size, no density floor and no
cap: a floor gives a small window a larger share of interface than a big one. The
viewport is the only input, so resizing a desktop window is a true preview of a phone.

Pick `ref_short` from the hand: `hit / ref_short * 390 >= 44` keeps a touch target at 44
CSS pixels on a 390-pixel phone. Nothing asserts it; check it by eye.

`ui_metrics()` also reports `portrait` and `in_hand`. They change no size. Use them to
turn a row into a column, move a control under the thumb, or replace a hover-only control.

## Public surface

The headers hold the contract of each call:

- `ui_tokens.h`: colours, type ramp, geometry and the canvas reference.
- `ui_metrics.h`, `ui_scale_policy.h`, `ui_safe_area.h`: the frame, the sizes and the
  device's insets.
- `ui_theme.h`: every style, built from tokens and the game's atlas regions.
- `ui_kit.h`: the widgets. Primitives (panel, tile, scrim, label, button plate, meter),
  composites (buttons by role, counter, badge, dialog, sheet, settings rows) and looks.
- `ui_look.h`, `ui_rgb.h`: a game's own face as data.
- `ui_shape.h`, `ui_shape_pack.h`: panels and radials drawn without art.
- `ui_icons.h` and `assets/icons/`: the glyph set, white CC0 masks.
- `ui_ad.h`, `ui_ad_policy.h`: rewarded-ad buttons with the portals' rule built in.
- `ui_hint.h`: first-minute hints, drawing only.
- `ui_world_anchor.h`, `ui_world_label.h`, `ui_screen_pack.h`: text over the world.

`example/native/` is the UI Lab: every widget in the real renderer, and the screens a game
copies from (`example/native/SCENES.md`).

Rules across them:

- **Button roles.** A screen picks a role, never a colour: neutral, confirm (green), ad (blue)
  and danger (red). Blue means a rewarded ad and nothing else, because portals read it so.
- **Sheets and dropdown lists** are open while the engine's overlay stack says so.
  `ui_kit_sheet_open` opens a sheet, `nt_ui_close(ctx, nt_ui_id(id))` closes it.
- **Layers.** All surfaces share one layer, so tree order stacks them. Icons lie above, then
  text shadow, then text.
- **Text** comes in as `const char *`. A game with localization converts its string type in one
  place and calls the kit from there.
- **The `on_world` role** outlines its glyphs. Set `NT_FONT_EMBOLDEN_ENABLED=ON` before adding the
  engine.

**Shapes instead of art.** Looks, and every plate under the shape theme
(`ui_theme_art_t.shapes`), draw with the uber material as quads that need no atlas region. The
context's base sprite material must be that one (`ui_kit_uber_material_desc`,
`ui_kit_shape_bind`); it also draws every plain sprite. Engine widgets that accept only atlas
regions (slider, progress, switches, combo) still need the art, and their style accessors
assert without it. The kit's own settings rows do not. A sheet's gloss and rivets are not
drawn as shapes, so Studio B keeps its art.

**Art from tokens.** `tools/gen_ui_kit.py --tokens <sheet> --out <assets/ui>` draws the slice9
art. Panel and tile colours are baked into the PNGs, so the art and the bound tokens must come
from one sheet. The generator draws at 16 times the size and averages down with BOX; the export
size and the slice9 geometry do not depend on that.

The kit is original work. Bought UI packs and other games are references to look at: never
import, trace or recolour their art, and never feed it to image generation.

## Validation

- `node --test features/ui-kit/tests/tokens_parity.test.mjs features/ui-kit/tests/icons_manifest.test.mjs`:
  the token sheet and the compiled tokens hold the same numbers, and the icon files match
  their manifest.
- `ctest --test-dir <consumer build dir> -R "test_ui_" --output-on-failure`: sizing, shape
  packing, world anchors, label placement and the ad rule.
- `node features/ui-kit/example/native/tools/lab.mjs shots`: every widget in the real renderer.
- Judge a game's layout by looking at frames
  (`ai_studio/runtime_automation/responsive_viewports.py`).

## Extension points

**Repainting.** The tokens are the seam. A game that wants its own face copies
`tokens/studio_b.json` or `tokens/studio_default.json`, edits it, and passes its own `ui_tokens_t` to
`ui_theme_init` — the feature is not touched and nothing is forked:

```c
/* game's src/ui/theme.c */
static const ui_tokens_t GAME_TOKENS = {
    .shell = 0xFF2B1E14U, .panel = 0xFF4A331FU, /* ...the rest of the sheet... */
};
ui_theme_init(&GAME_TOKENS, &art);
```

and the art is redrawn from the matching sheet:

```
node ai_studio/dev_environment/python_run.mjs features/ui-kit/tools/gen_ui_kit.py --tokens design/ui_tokens.json --out assets/ui
```

Partial overrides work the same way: start from a copy of the default struct,
change the fields that matter, pass that. A game that only wants different
action colours never touches geometry, and its art keeps regenerating from the
default sheet.

A new UI example selects Studio B (`ui_tokens_studio_b()`) explicitly. A game stays on
`studio_default` until its own theme binding says otherwise and its art is regenerated.

An unbound art region simply does not draw, so a game may bind fewer than the kit knows.

A game-specific widget composes the kit's pieces in game code. What belongs here is what a
second game would use unchanged.
