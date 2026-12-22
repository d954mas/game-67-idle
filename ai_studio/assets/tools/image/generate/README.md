# image/generate — one image through the official Codex CLI

`generate.py` runs `codex exec` with a read-only sandbox, takes the picture from
Codex's own `generated_images/<thread>/` folder, optionally removes a flat key
background with `../alpha_matte/` or solves transparency from a white/black pair
with `../alpha_dualplate/`, and writes a provenance record beside it.

A missing file in that folder is an error: it means the image tool never ran.

Usage rules live in `.codex/skills/nt-asset-image-generation/SKILL.md`; run with
`--help` for the options. Tests: `generate_test.py`, without calling Codex.
