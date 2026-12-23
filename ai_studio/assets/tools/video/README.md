# Frames to a spritesheet

Turns a folder of PNG frames into a flipbook: `matte` cuts the background, `sheet` packs
the result. Where the frames come from is up to you.

```
node ai_studio/assets/tools/video/matte/matte.mjs --frames <dir> --out <run>/matte --tool corridorkey
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/video/sheet/pack_sheet.py --run-dir <run>
```

- `--tool corridorkey` (the default) keeps glow and other soft edges on a green or blue
  background. It needs an NVIDIA GPU and the CorridorKey install.
- `--tool key_matte` cuts opaque sprites on a flat key colour in the repo `.venv`,
  about 0.3 s per frame.

`corridorKeyRoot` names the CorridorKey install. It is a machine-local key in the
gitignored `ai_studio/studio.config.local.json`; `CORRIDOR_KEY_ROOT` wins over it.
CorridorKey is CC-BY-NC-SA-4.0: its README allows processing images for commercial
projects and forbids reselling the tool or a paid inference API.

Options, provenance and tests: [matte](matte/README.md), [sheet](sheet/README.md).
