# Image Asset Tools

Tools for raster images. Which one cuts a given background: `route/README.md`.
Each folder holds a script, its tests and a README.

## Python environment

The tools use the root `.venv/` named by `pythonPath` in
`ai_studio/studio.config.json`; nothing else is searched. A missing environment or
package is an error that names the setup command:

```
node ai_studio/dev_environment/python_setup.mjs
```

Pinned versions: `ai_studio/python/requirements.direct.txt`.

## Tools

- `generate/`: one image through the official Codex CLI, with an optional cutout.
- `route/`: which cutout method suits which background, and a check for one source.
- `alpha_matte/`: opaque art and holes on a flat key colour.
- `alpha_dualplate/`: hair, fur, glow, glass and soft shadow from a white and black plate pair.
- `corridorkey/`: soft edges and glow on a flat green background (GPU).
- `birefnet_cutout/`: a ready image on an unknown background.
- `_bridge/`: shared Node code, not a tool.
