# Architecture Map

Who owns which folder of the Studio. `../tree.json` is the only source; it lists durable
modules, not files.

## A node

- `id`, `title`, `kind`: identity and display.
- `owner`, `description`: responsibility.
- `entry`: the document to read first. `verifyDomain`: the check that proves the module.
- Optional locators: `path`, `contract`, `store`, `boundary`; optional `children`.
- Optional `coverage`: `subtree` (default) takes everything below the path;
  `direct-files` only the files right inside it, so a new child folder stays unmapped;
  `self` only the exact path.

Tests, fixtures, generated output and helpers belong to their module's coverage and get no
node.

## Validation

```powershell
node ai_studio/architecture_map/validate_map.mjs --strict
node ai_studio/architecture_map/validate_map.mjs --hygiene
```

`--strict` compares the map with the files in the Git index, so stage new and deleted files
first. It fails on an unmapped or doubly mapped path, a locator that points nowhere, and
a missing required field, a retired field, an unknown coverage or verification domain. A
`description` is required, at most 240 characters, and states the module's purpose: no
commands, routes, test or UI details. The Studio root, `templates`,
`features` and `games` use `direct-files`: a new module, template, feature or game fails
until someone decides who owns it. `--hygiene` lists untracked files.

Private games never enter the report. If they cannot be recognized, validation stops
instead of printing their paths. Validation never edits the map.

## Page

`index.html` draws the tree at `/architecture_map/` of the [Studio site](../studio_shell/README.md).
`api.mjs` serves `GET /api/architecture-tree` and `GET /api/architecture-validation`. The
generated `validation-report.json` is local.
