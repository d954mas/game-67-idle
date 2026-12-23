# Items Workbench

Studio page for a registered template's or game's item catalog: a compact table, one
item's detail (levels, costs, where each value is written), charts, release state,
diagnostics and built icons.

It offers only fields whose recorded source matches the selected literal, curve or
override. A preview changes nothing. Apply sends the reviewed patch with the source hash
it expects, and Undo replays the inverse patch the CLI returned.

## Boundary

The page neither parses nor evaluates the catalog and defines no second schema. `ops.mjs`
asks the same CLI agents use, and edits go through it too:

```powershell
node ai_studio/dev_environment/python_run.mjs features/items-core/scripts/items_cli.py --project-root <game> list
node ai_studio/dev_environment/python_run.mjs features/items-core/scripts/items_cli.py --project-root <game> validate
node ai_studio/dev_environment/python_run.mjs features/items-core/scripts/items_cli.py --project-root <game> schema
```

Containers are saved state, not catalog definitions, so they are not shown.

## Behaviour worth knowing

- Routes are in `api.mjs`. Private games need `?include-private=true`.
- Expensive requests share one queue. Duplicate reads join, overflow answers HTTP 429, and
  one slot is kept for edits, so a flood of reads cannot block Apply. CLI work past its
  30-second deadline is killed with its process tree and answers HTTP 504.
- A folder with no `items.lua.json` is a valid empty state. Broken Lua shows as
  `content_error`; failed validation shows as `validate.ok: false`, not as a server error.
- `items.lock.json` only labels ids: `shipped` when in `def_ids`, `removed` when in
  `removed` alone, `draft` otherwise. Whether the receipt is compatible is the CLI's answer.
- Icons come from the built `game.ntpack`. The parser caps every size before using an
  offset, and a missing build gives a reason instead of an icon.
