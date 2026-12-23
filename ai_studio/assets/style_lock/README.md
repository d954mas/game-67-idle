# Art contract and style lock

Two files describe a game's look. `design/art/art_contract.json` is the broad taste
brief used to judge screenshots. `design/style_lock.json` is the compact contract for
generating assets, and it points at the brief.

## The art contract

It has no fixed schema. Write what a reviewer needs to answer "does this look right for
this game?", which a generic readability check does not:

- audience, player fantasy and platform;
- shape language, materials, palette, and the scale of characters, rewards and controls;
- UI hierarchy and typography, camera, and how the world separates from the background;
- references that fit and references that do not, each with the reason;
- what is forbidden, what looks cheap here and what looks expensive.

Judge the art against screenshots and these references, and name the exact mismatch; a
score alone proves nothing. When the result is unclear, ask the lead.

## The style lock

Start from `style_lock.example.json` and check it:

```powershell
node ai_studio/assets/style_lock/validate.mjs games/<game-id>/design/style_lock.json
```

The lock owns only what must repeat exactly: prompt inputs, 2-3 owned exemplar images
covering both `world` and `gui`, background preparation and asset dimensions. Do not copy
the contract into it. `validate.mjs` names any rule the file breaks; the structure is in
`style_lock.schema.json`.

`draft` is exploration state. `accepted` means the lead has chosen one shared
direction for world/sprites and GUI. Pass the lock's `prompt_preamble` and its
exemplars (`--ref`) to `../tools/image/generate/generate.py`, and record the lock id with
the accepted asset. Style acceptance is the lead's decision against the exemplars, never
an automatic gate.

Locks accepted before the Canvas editor was retired keep their `canvas://` refs
and stay valid. They name projects on the lead's synchronized disk;
`canvas_names.tsv` beside `canvas_projects/` there maps image names to files.
