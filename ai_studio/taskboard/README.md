# Taskboard

The durable state of current work: Markdown files under
`ai_studio/taskboard/items/` for the Studio and `games/<id>/.ai_studio/taskboard/items/`
for a game.

**Creating items is the lead's, in every store.** `new project`, `new epic`,
`new task` and `reopen` run only at the lead's request; an agent proposes work in
its reply and waits. `set` is the agent's half: status, log, closure evidence.

## Commands

```powershell
node ai_studio/taskboard/cli.mjs context --game <game-id> --json
node ai_studio/taskboard/cli.mjs list --game <game-id> --json
node ai_studio/taskboard/cli.mjs show T0001 --game <game-id> --json
node ai_studio/taskboard/cli.mjs set T0001 --game <game-id> --status doing --log "..." --json
node ai_studio/taskboard/cli.mjs validate --json
node ai_studio/taskboard/cli.mjs help
```

- `context` is where to start: at most five rows without bodies. `currentWork`
  holds `todo`, `doing` and `review`; `readyQueue` fills the remaining rows with at
  most three ranked `backlog` tasks. `stale_review` names cards untouched in
  `review` for 7 days. Only `show` returns a body.
- `list` shows `backlog` through `review`; `--ideas` shows raw intake.
- The CLI edits the board of the Studio checkout that contains it, whatever the
  shell's folder is, so a feature workspace logs to its own copy. `TASKBOARD_ROOT`
  points it elsewhere.

## Stores

- Without `--game <id>` or `--store game:<id>` the command works on the Studio
  store. Work on a private game never goes there. Reads over all stores need
  `--include-private`; frozen games
  (`games/README.md#frozen-games`) also need `--include-frozen`. `validate` always
  covers the frozen ones.
- Each store counts its own `P###`, `E###` and `T####`. A reference that crosses
  stores is written `game:<id>:T0001`; reads over several stores refuse a bare id
  that is ambiguous.

## Items

- Projects own work, epics group it, tasks are the cards.
- Project and epic status: `idea`, `active`, `done`. Project kind: `ai-studio`,
  `game`, `template`, `tooling`, `research`, `other`. Priority: `P0` to `P3`.
- Task status:
  - `idea`: raw intake, not to be implemented;
  - `backlog`: scope is clear and `## Done when` can be checked;
  - `todo`: selected next;
  - `doing`: in work;
  - `review`: waits for a human;
  - `done`: criteria checked and evidence logged, or closed on purpose.
- From `backlog` on, a task needs non-empty `## What` and `## Done when`.
- A task takes its project from its epic; `validate` rejects a mismatch and a
  missing reference.
- Prefer `new` to a hand-made file: it reserves the id and writes the sections.
  Run `validate` after bulk edits.

`## Log` holds what the next session needs: decisions, evidence, open problems,
the next step. Log when the status or the evidence changes, when work pauses, and
when a delegated result is accepted or rejected.

## Closing

A task is created open and closed with `set --status done`. The command refuses
unless one of these holds:

- `## Done when` has at least one `- [x] criterion` and no unchecked box;
- the log has a waiver, which these two options write together:

```powershell
node ai_studio/taskboard/cli.mjs set T0001 --status done --waiver-reason "superseded" --closure-evidence "E001 decision" --json
```

Evidence must outlive the session: a waiver that points into `tmp/` or an agent
scratchpad is refused. If a check was too slow or unavailable, write that down; do
not close silently. A task from a feature workspace goes to `done` after its branch
is merged, in the main game checkout.

## Archive

A closed task moves to the ignored `items/archive/pending/<epic>/`. Sealing packs
the pending files into a new ZIP, verifies it, and only then deletes them:

```powershell
node ai_studio/taskboard/cli.mjs archive seal --name <batch-name> --json
node ai_studio/taskboard/cli.mjs show T0001 --archive --json
node ai_studio/taskboard/cli.mjs list --archive --json
node ai_studio/taskboard/cli.mjs reopen T0001 --status todo --log "why" --json
```

- A sealed ZIP is never changed. `.counters.json` keeps ids unique after files leave.
- Normal reads and repository search skip the archive. Open one archived task only
  for linked evidence, a regression or the lead's request.
- `reopen` keeps the id and defaults to `backlog`. A sealed copy stays in its ZIP;
  the new file names the batch in `reopened_from`. Two pending copies or a broken
  `reopened_from` chain are errors to fix by hand.

## Code

`store.mjs` owns the files, rules and validation; `stores.mjs` selects Studio and
game stores; `archive.mjs` the ZIP batches; `cli.mjs` the commands; `api.mjs` only
the HTTP side. Other code calls `store.mjs` or `stores.mjs`, never `api.mjs`.

The board page is `/taskboard/` on the Studio site
([studio_shell](../studio_shell/README.md)).
