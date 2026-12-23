# Frames with the background cut out

`matte` cuts the background from a folder of PNG frames. Where the frames come from is up
to you; pack the result into a sheet with a few lines of Pillow, one frame size per cell.

```
node ai_studio/assets/tools/video/matte/matte.mjs --frames <dir> --out <run>/matte --tool corridorkey
```

- `--tool corridorkey` (the default) keeps glow and other soft edges on a green
  background; the hint it starts from finds green only, so do not use blue. It needs an NVIDIA GPU and the CorridorKey install.
- `--tool key_matte --key 0,255,0` cuts opaque sprites on a flat key colour in the repo
  `.venv`, about 0.3 s per frame. It cannot recover soft alpha.

The output is RGBA frames and a `report.json` with the tool, settings and timings.

`corridorKeyRoot` names the CorridorKey install. It is a machine-local key in the
gitignored `ai_studio/studio.config.local.json`; `CORRIDOR_KEY_ROOT` wins over it.
CorridorKey is CC-BY-NC-SA-4.0: its README allows processing images for commercial
projects and forbids reselling the tool or a paid inference API.

Do not switch to MatAnyone: its S-Lab 1.0 licence is non-commercial, and it leaves green
fringes on glow.

Keep two choices in `matte.mjs` when you change how it starts CorridorKey. It calls the
tool's own venv directly, because `uv run` re-syncs it and can drop the CUDA packages. It
sets `CORRIDORKEY_SKIP_COMPILE=1`, because the compiled path fails on Windows CUDA.
`../image/corridorkey/` uses the same launcher for single images.
