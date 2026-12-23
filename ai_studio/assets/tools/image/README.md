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

Pinned versions: `ai_studio/python/requirements.direct.txt`. `vitmatte_matte/` has its
own environment.

## Tools

- `generate/`: one image through the official Codex CLI, with an optional cutout.
- `route/`: which cutout method suits which background, and a check for one source.
- `alpha_matte/`: opaque art and holes on a flat key colour.
- `alpha_dualplate/`: glow, glass and soft shadow from a white and black plate pair.
- `corridorkey/`: soft edges and glow on a flat green background (GPU).
- `vitmatte_matte/`: thin detail on a flat key: web, mesh, fur, hair (GPU).
- `birefnet_cutout/`: a ready image on an unknown background.
- `quality_gate/`: spill, halo, alpha noise, margins and aspect of a cutout.
- `_bridge/`: shared Node code, not a tool.
