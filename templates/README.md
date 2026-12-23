# Templates

Starting points for games live in `templates/<template-id>/`. There is one,
`template`: a runnable game with an empty screen. How to create a game, and when to
start from an existing one instead: [games/README.md](../games/README.md).

## What a template is

- `template.json` is its identity. `games/new_game.mjs --template <id>` and the
  Studio find templates by scanning for it; there is no registry.
- `game-dependencies.json` names only the shared modules the template really
  compiles, with their exact versions. Creation turns it into the game's
  `dependencies.json`. A module whose `feature.json`
  has the status `specified` cannot be listed.
- A new game is a copy. Later template edits do not change existing games.

## What the starter may contain

An application lifecycle, an input boundary, game-owned state with save and load, a
pack and build path, and places for logic and presentation. No sample gameplay,
currencies, progression, HUD, settings screen or sample world. Structure rules:
[template/CONVENTIONS.md](template/CONVENTIONS.md).

A mature shared module is not a reason to install it in the starter. Examples to copy
and tests of shared modules live in
[feature_testing](../ai_studio/feature_testing/README.md); removing a module from the
starter must not remove its tests there.

## Proof of a change

Run `node tools/game.mjs test --template-proof` in `templates/template`, then launch
it and take a screenshot: the expected picture is one uniform colour, with no
entities, HUD or menus.
