---
name: nt-game-feature
description: "Extract or integrate reusable game capabilities; choose shared modules, optional copyable references, or game-owned code."
---

# NT Game Feature

`features/README.md` lists the existing modules and decides what is a shared
module, a copyable reference or game code. Each module's `README.md` holds its
contract, `INSTALL.md` its wiring, `feature.json` its version and dependencies.
Copyable references: `ai_studio/feature_testing/consumer/src/features/README.md`.

## Shape

- A shared module is universal: a game adopts it in a few calls and customizes it
  through its own data and callbacks, never by editing module code. Defaults work.
- No game names, balance or copy inside. The game supplies kinds, numbers, art and
  behavior.
- Add a customization point only for a real consumer, not in advance.

## Extraction

- When an API changes, migrate every caller in the same change; no compatibility
  adapter, because the lead is the only user of these APIs.
- Record where the code came from inside the private game. Private identifiers and
  restricted assets never enter tracked Studio files.
- Remove the game's old implementation only after the module works in an isolated
  consumer (`games/new_game.mjs` makes one) and in the source game.

## Before merging

Run the module's own checks and `node ai_studio/game_tools/live_games.mjs`, and
update the version and the games' dependency records.

Items: `nt-game-items`. State, saves and migrations: `nt-game-state-management`.
