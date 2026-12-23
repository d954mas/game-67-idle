# Image Asset Tools

Tools for raster images. Which one cuts a given background: `route/README.md`. When to
generate and how to ask for a cutout: `.codex/skills/nt-asset-image-generation/SKILL.md`.

- `generate/generate.py`: one image through the official Codex CLI, with an optional cutout
  and a provenance record beside it. `--help` lists the options. `codex made no image`
  means there is no result; the text after it is Codex's own reason.
- `route/`: which cutout method suits which background, and a check for one source.
- `alpha_matte/key_matte.py --image <in.png> --out <out.png>`: opaque art and holes on a flat
  key colour. It takes the key from the border and clears invisible specks. For
  the crops of a sheet import `key_matte_cutout` and pass the key and
  `max_dim=max(crop.size)`: the default 512 blurs the edge of a larger crop.
- `alpha_dualplate/`: hair, fur, glow, glass and soft shadow from a white and black plate pair.
- `corridorkey/`: soft edges and glow on a flat green background (GPU).
- `birefnet_cutout/`: a ready image on an unknown background.
- `_bridge/`: shared Node code, not a tool.

The distance to a key colour is `key_distance` in `../lib/color.py`; import it instead of
writing another one.

## Python environment

The tools use the root `.venv/` named by `pythonPath` in
`ai_studio/studio.config.json`; nothing else is searched. A missing environment or
package is an error that names the setup command:

```
node ai_studio/dev_environment/python_setup.mjs
```

Pinned versions: `ai_studio/python/requirements.direct.txt`.
