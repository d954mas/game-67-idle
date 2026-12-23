# AI Studio

## Verify

```powershell
node ai_studio/studio.mjs describe --json
node ai_studio/studio.mjs verify --changed
node ai_studio/studio.mjs verify --domain assets
node ai_studio/studio.mjs verify --full
```

- `--changed` picks the owner domains of the shared files Git reports as changed.
  A shared path without an owner fails. It never runs `games/<id>`; only
  `games/README.md` and `games/new_game*.mjs` belong to a domain.
- `--domain <id>[,<id>]` runs the named owners.
- Both keep to the everyday checks: the `core` tier of the native tests, and the
  Blender tool tests only while files under `ai_studio/assets/tools/blender/` are
  uncommitted.
- `--release` adds the `slow` native tier, the network integration build, and the
  web, package and platform proof. CI always passes it; pass it yourself after
  changing `features/network-core`, `online-room` or `body-sync`.
- `--full` runs every domain, up to three in parallel, with `--release` on.
- Exit codes: `0` pass, `1` failure, `2` blocked or missing setup.
- Runs queue per machine, across sessions and worktrees: a second `verify` starts
  when the first ends or dies, or after 20 minutes. `--no-wait` starts anyway;
  overlapping runs oversubscribe the CPU and fail on timeouts.

## Modules

| Folder | Owns |
| --- | --- |
| [game_tools](game_tools/README.md) | the build, test, package and release CLI behind every game's `tools/game.mjs` |
| [runtime_automation](runtime_automation/README.md) | scenarios, DevAPI client, screenshots, video, performance measurement |
| [workspace](workspace/README.md) | finding games, the privacy check, parallel feature workspaces, cleanup of drafts |
| [taskboard](taskboard/README.md) | projects, epics and tasks |
| [assets](assets/README.md) | the asset library, sourcing, licenses, image, audio, model and Blender tools |
| [game_design](game_design/knowledge_base/README.md) | reusable design knowledge and its sources |
| [shaders](shaders/README.md) | GLSL rules, offline compilation and vendor profiling |
| [store_kit](store_kit/README.md) | what each portal's draft form asks for, and the checker |
| [feature_testing](feature_testing/README.md) | the test consumer of `features/` |
| [studio_shell](studio_shell/README.md) | the local Studio site that hosts the browser pages |
| [game_page](game_page/README.md) | the read-only page of one game |
| [architecture_map](architecture_map/README.md) | the ownership map over `tree.json` |
| [dev_environment](dev_environment/README.md) | the Studio Python environment, generated VS Code tasks |
| [core_harness](core_harness/README.md) | agent skills and hooks, session profiling, document checks |

A new module needs a README, an entry in `tree.json` and a check in `studio.mjs`,
or a stated reason to have none. `config.mjs` loads `studio.config.json` and the
ignored `studio.config.local.json`; the meaning of a key belongs to the module
that reads it.
