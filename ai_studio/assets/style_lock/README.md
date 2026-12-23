# Art contract and style lock

Two files describe a game's look. `design/art/art_contract.json` is the broad taste
brief used to judge screenshots. `design/style_lock.json` is the compact contract for
generating and checking assets, and it points at the brief. Validate the lock with:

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

## The art contract

It has no fixed schema: the validator checks only that the lock's `art_contract_ref`
names an existing `art_contract.json` inside the game's `design/`. Write what a reviewer
needs to answer "does this look right for this game?", which a generic readability check
does not:

- audience, player fantasy and platform;
- shape language, materials, palette, and the scale of characters, rewards and controls;
- UI hierarchy and typography, camera, and how the world separates from the background;
- references that fit and references that do not, each with the reason;
- what is forbidden, what looks cheap here and what looks expensive.

Judge the art against screenshots and these references, and name the exact mismatch; a
score alone proves nothing. When the result is unclear, ask the lead.

## The style lock

The lock owns only what must repeat exactly: prompt inputs, accepted owned exemplars,
background preparation, asset dimensions and technical-gate thresholds. Do not copy the
contract into it.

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
