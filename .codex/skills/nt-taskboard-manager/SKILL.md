---
name: nt-taskboard-manager
description: "Inspect, plan, update, or close Studio Taskboard work. Create items only when the human lead requests them or invokes the item-creation workflow."
---

# NT Taskboard Manager

Each game has its own board: pass `--game <game-id>`. Drop it only for work on the
Studio itself. Private game work never goes to the Studio board.

```powershell
node ai_studio/taskboard/cli.mjs context --game <game-id> --json
node ai_studio/taskboard/cli.mjs list --game <game-id> --json
node ai_studio/taskboard/cli.mjs show T#### --game <game-id> --json
node ai_studio/taskboard/cli.mjs set T#### --game <game-id> --status <status> --log "..." --json
node ai_studio/taskboard/cli.mjs validate --game <game-id> --json
```

- Only the lead creates items: on their request, or inside `/to-spec` and
  `/to-tickets`. Otherwise propose the work in the reply and wait.
- `idea` becomes `backlog` once its scope and done criteria can be checked.
- Mark `done` only when the acceptance criteria are checked and the evidence is
  logged; the command refuses otherwise. Then validate the board.
- An update the lead already asked for needs no extra confirmation.

Fields, statuses and closing options: `ai_studio/taskboard/task-store-reference.md`.
Archive, the board page and the API: `ai_studio/taskboard/README.md`.
