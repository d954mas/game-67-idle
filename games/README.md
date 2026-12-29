# Games

Working games live in `games/<game-id>/`, private ones in
`games/private/<game-id>/` with their own nested Git repository. Each is an
independent copy that owns its files; later changes to its source do not reach it.
Games compile `features/` and the engine from the Studio checkout they sit in.

## Create a game

Start from the existing game whose look, lighting or HUD is closest: they already
work there. Take the blank template only when the architecture genuinely differs,
and ask the lead which game when it is unclear.

```powershell
node games/new_game.mjs --id <game-id> --visibility private --from games/private/<source-id>
node games/new_game.mjs --id <game-id> --visibility private
node games/new_game.mjs --id <game-id> --visibility public
```

Without `--from` or `--template <template-id>` the source is `templates/template`.
`--title` and `--storage-namespace` default to the id.

- `public`: a tracked game. Creates or reuses its Taskboard project in the Studio
  and refreshes the generated VS Code entries.
- `private`: initializes the nested repository and the game's own `.ai_studio/`
  stores, and installs the parent repository's pre-commit privacy check. The parent
  Git ignores `games/private/`. Do not put private game ids, remotes, task logs or
  evidence paths in tracked Studio files.

### From another game

- `--from` a game works only with `--visibility private`. The source needs a nested
  Git repository and a `dependencies.json` that matches the current engine and
  feature versions.
- Tracked files are copied from the working tree, with their uncommitted edits.
- Left out: untracked files, build and cache folders, the source's `.ai_studio/`
  stores, restricted assets, the source's purchased-export grant, `.env` files and
  profile folders. Supply missing licensed files yourself, with the right to use
  them.
- `metaserverUrl` in `config/network.json` becomes empty, so the new game cannot
  enter the source game's service.
- `--replace` cannot replace the source.

## Where things go

A game's GDD, accepted facts, reference lessons and playtest findings live in its
`design/`; rules that hold for several games go to the shared
[knowledge base](../ai_studio/game_design/knowledge_base/README.md). Private games keep
editable binary sources and their required inputs in [each game's Git LFS](../ai_studio/assets/external_game_workfiles.md).

## Games with real players

A game with real players has the line `Real players: yes` in its own `README.md`; the
lead decides which. Its saves must survive every update. The saves of any other game may
be reset.

## Frozen Games

A game nobody is developing is frozen instead of ported. Its `game.json` gets:

```json
"lifecycle": { "state": "frozen", "studioCommit": "<full Studio SHA>", "since": "YYYY-MM-DD" }
```

`studioCommit` is the Studio revision the game was last ported to. A frozen game is
expected to break as the Studio moves on; nobody repairs it in place.

- `version_drift.mjs`, `live_games.mjs` and multi-game migrations skip frozen games.
- Taskboard leaves them out of reads over all stores
  (`ai_studio/taskboard/README.md#stores`).

To revive a game: create a Studio worktree at `studioCommit`, build the game there
to confirm the last known state, then port it forward on a branch to the current
Studio and remove `lifecycle` in the same change.
