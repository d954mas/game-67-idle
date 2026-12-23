# Copyable feature references

Two features here exist to be copied into a game and then owned by it:

- [settings](settings/README.md): the settings screen and its saved preferences.
- [resource_panel](resource_panel/README.md): a counter and bar HUD widget.

Follow each `INSTALL.md`. A game's own copy may change freely; a fix that helps every
game comes back here. [items](items/README.md) is the consumer's own side of
`features/items-core`: grants, containers and the catalog build. Modules compiled in
place, and how to choose between a module, a reference and game code:
[features/README.md](../../../../../features/README.md).

## How a copied feature is built

- One folder, one public header `<id>.h`; everything else is `static`, and every
  exported symbol starts with `<id>_`.
- The header's first line names the layer: `// feature-layer: L1` offers an API and
  knows no screens; `L2` is a screen or widget. Include only a lower layer and the
  shell, never another `L2` feature.
- The game calls the feature from the phases in `game_features.c`, one line per
  feature, with no registry or hook table. The order of calls in
  `game_features_draw_ui` is the drawing order.
- The game decides when a feature shows: the feature offers `open`, `close` and
  `is_open` and never adds itself to navigation.
- Saved state is the feature's own fragment, registered once in
  `src/shell/shell_boot.c`. Another feature reads it through the owner's functions.
- A feature never writes to a pack. It takes art as handles from the game, and works
  without them.
