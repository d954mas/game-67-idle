# Games

Working games live here as `games/<game-id>/`.

There can be multiple games at the same time. Each game is an independent copy
created from a template or another explicit source folder, then customized in
place.

Asset Viewer and other Studio tools discover public game-local sources directly
from `games/<id>/game.json`.
Use an explicit visibility choice when creating a new game:

```powershell
node games/new_game.mjs --id <game-id> --visibility public
```

The public/tracked flow creates/reuses a parent Taskboard project, lays down the game-owned `design/`
and `.ai_studio/` scaffolds, and refreshes VS Code build/run entries.

Private commercial games must be explicit:

```powershell
node games/new_game.mjs --id <private-game-id> --visibility private
```

The private flow creates `games/private/<private-game-id>/`, initializes its
nested Git repository, installs the parent repository's pre-commit privacy
preflight, creates the
game-owned `.ai_studio/` scaffold, and skips parent Taskboard and
generated `.vscode` entries. The committed `games/private/` ignore keeps the
whole root out of parent Git. Do not put private game ids, remotes, task logs,
or evidence paths in tracked Studio files.

Start a new game from the existing one whose look, lighting or HUD is closest: they
already work there. Take the blank template only when the architecture genuinely
differs, and ask the lead which game when it is unclear.

To create a separate private derivative, pass `--from games/private/<source-id>`
with a fresh `--id`, `--title` and optional `--storage-namespace`. The source
must own a nested Git repository and a valid `dependencies.json` lock matching
the current engine and feature versions. The lock is preserved. Tracked files
are copied from the working tree, including tracked edits; untracked files,
build/cache directories and the source `.ai_studio/` stores are omitted.
Restricted assets, source-specific purchased-export grants, local `.env` files
and profile/runtime directories are also omitted; missing licensed resources
must be supplied locally under authorization for the derivative.
The destination gets fresh Git metadata, storage/title bindings and Studio
stores. Its source remains unchanged; `--replace` cannot replace the source.
When present, `config/network.json` must contain a string `metaserverUrl`;
creation resets that address to empty in the derivative and preserves its other
fields, so the new game cannot enter the source game's service automatically.

For backward compatibility, omitting `--visibility` still creates a public
tracked game. Human-facing, agent-facing, or Studio browser flows should add
`--require-visibility` so a missing public/private choice fails before any game
files are copied.

Each game owns its private design knowledge base under
`games/<game-id>/design/knowledge/`. Keep accepted game-specific facts, reference
lessons, playtest findings, and build observations there. Keep reusable
cross-game rules in the shared game-design knowledge base.

The workspace catalog is not a record of which template a game came from. Template
choice is only used at creation time because the template is copied.

Reusable feature packs can be copied from `features/`, but after copying the
game owns and may customize its local feature code, assets, and state.

Heavy authoring files that are not themselves runtime/build assets live in the
synchronized external workspace at
`<YandexDisk>/gamedev/games/<game-id>/`. Keep generators, manifests,
provenance and hashes in the game repository; promote only the reviewed files
actually consumed by the game into its asset root. The complete classification
and manifest contract is in
`ai_studio/assets/external_game_workfiles.md`.

`.vscode/tasks.json` and `.vscode/launch.json` are generated from scanned public
game and template folders. Private games need explicit workspace activation.

## Frozen Games

A game nobody is developing is frozen instead of ported. Its `game.json` gets:

```json
"lifecycle": { "state": "frozen", "studioCommit": "<full Studio SHA>", "since": "YYYY-MM-DD" }
```

`studioCommit` is the Studio revision the game was last ported to. Games build
`features/` and the engine from the Studio checkout they sit in, so a frozen game
is expected to break as the Studio moves on; nobody repairs it in place.

- `ai_studio/workspace/version_drift.mjs` skips frozen games; agents porting a
  Studio contract or running a multi-game migration skip them too.
- Taskboard aggregate context (`--include-private`) leaves frozen stores out;
  `--include-frozen` or `--game <id>` brings one back, and `validate` always
  covers them.

To revive a game: create a Studio worktree at `studioCommit`, build the game
there to confirm the last known state, then port it forward on a branch to the
current Studio and remove `lifecycle` in the same change.
