# Style lock

Style lock is the game-owned operational contract shared by asset generation
and technical art checks. A game stores
its accepted copy at `games/<game-id>/design/style_lock.json` and validates it
with:

```powershell
node ai_studio/assets/style_lock/validate.mjs games/<game-id>/design/style_lock.json
```

Start from `style_lock.example.json`. `style_lock.schema.json` is the portable
structural JSON Schema. Cross-field ownership rules (matching game id, unique
exemplars) are intentionally enforced by the
dependency-free fail-closed `validate.mjs`, because JSON Schema cannot express
those equalities. The CLI additionally binds the lock to the current Studio
workspace at `games/<id>/design/style_lock.json` or
`games/private/<id>/design/style_lock.json`, resolves links physically, and
requires the exemplars and a regular `art_contract_ref` file inside that game's physical design directory.

## Division of responsibility

`design/art/art_contract.json` remains the broad taste and screenshot-review
brief: audience, fantasy, materials, camera, UI hierarchy, and yes/no
references. `design/style_lock.json` is its compact operational twin. It links
back through `art_contract_ref` and owns only repeatable prompt inputs, accepted
owned exemplars, background preparation, asset dimensions, and calibrated
technical-gate thresholds. Do not copy the whole art contract into the lock.

`draft` is exploration state. `accepted` means the lead has chosen one shared
direction for world/sprites and GUI. Pass the lock's `prompt_preamble` and its
exemplars (`--ref`) to `../tools/image/generate/`, and record the lock id with
the accepted asset.

## v1 invariants

- One lock id and game id, both lowercase slugs.
- A confined `design/.../art_contract.json` link.
- A non-empty prompt preamble and negative prompt.
- 2-12 unique colors and an explicit transparent or magenta/green chroma rule.
- 2-3 owned exemplar images covering both `world` and `gui`: files under the
  game's `design/` or `assets/`, with `canvas_ref` set to `null`.
- Fixed generation size and complete deterministic gate thresholds. Chroma
  locks require spill/halo ratios; native-transparent locks use `null` for
  those two color-key metrics.
- `model_checkpoint` stays `null`.

Locks accepted before the Canvas editor was retired keep their `canvas://` refs
and stay valid. They name projects on the lead's synchronized disk;
`canvas_names.tsv` beside `canvas_projects/` there maps image names to files.

The formulas behind `technical_gate` are in the
[post-cutout quality gate](../tools/image/quality_gate/README.md). Accept a
game's values only after its real broken and clean art separates; the committed
example is not universal tuning. Style acceptance is the lead's decision against
the exemplars, never an automatic gate.
