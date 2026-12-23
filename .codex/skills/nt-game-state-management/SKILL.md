---
name: nt-game-state-management
description: "Change schema-first game state, generated APIs, saves, migrations, item catalogs and ownership, DevAPI state commands, or state fixtures."
---

# NT Game State Management

Use the schema-first contract owned by `features/game-state/`.

## Start

Identify the owning schema and affected callers. Read relevant
`features/game-state/README.md` sections for contracts,
`features/game-state/INSTALL.md` for wiring, and
`features/game-state/feature.json` for versions/dependencies. Inspect the generator when its
output or behavior must change.

## Change workflow

- For storage/API changes, edit the schema or generator and regenerate; never
  hand-edit generated state files. Add migrations and fixtures for persisted
  shape changes when the game has real players; before that, reset old saves.
  The game's `design/` says which it is; if it does not, ask.
- For gameplay or semantic DevAPI behavior, change domain actions and callers;
  change the schema only when the state contract needs it.
- Verify affected save/runtime behavior. Run generator tests when generator or
  generated-output behavior changes; complete the owner's applicable checks.

```powershell
node ai_studio/dev_environment/python_run.mjs features/game-state/scripts/generate_state.py
node ai_studio/dev_environment/python_run.mjs features/game-state/scripts/generate_state_test.py
```

Use explicit `--schema` and `--out-dir` for game variants or build-local outputs.
Report changed contracts, checks, and any unverified migration/runtime behavior.

## Items and currencies

`features/items-core/README.md` holds the contract and the `items_cli.py` commands,
`features/items-core/INSTALL.md` the wiring, `features/items-core/feature.json` the
version. Edit the game's Lua catalog directly; the game build validates it.

- Change what a player owns only through the module's functions, never in the raw
  saved state.
- Reason tags and the new-game set belong to the game.
- Before removing or renaming an item real players own, write the migration for
  old saves.
- `seal-receipt` records the released item list. Run it only after the migration
  and its checks pass.

## Routing

- Contract, save envelope, migrations, DevAPI, domain actions, and tests:
  `features/game-state/references/contract.md`.
- Runtime proof: a scenario (`ai_studio/runtime_automation/README.md#scenarios`).
