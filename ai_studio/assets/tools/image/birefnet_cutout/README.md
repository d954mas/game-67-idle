# image/birefnet_cutout — BiRefNet-general neural cutout (arbitrary background)

For a ready image on an arbitrary or unknown background: no chroma key and no
white/black plate pair. When either exists, `../route/README.md` names a better method.

Thin wrapper over rembg's ONNX runtime bridge to the BiRefNet-general
checkpoint. It does NOT despill or edge-decontaminate (rembg's own
`naive_cutout` just composites image x mask); it is a mask/alpha source, not a
full hygiene pipeline like `../alpha_matte/`.

## Explicit weaknesses (do not use this where these apply)

- Soft glow and thin detail: loses to CorridorKey and ViTMatte (alpha error 13.72 and
  5.58 against ViTMatte's 1.26 and 0.63 on the glow and fur test images).
- Flat monochrome line art over a busy background: alpha error 9.92 against 3.95 for
  isnet. The model learned from photographic objects, not vector art.
- Its win is opaque art on a busy background: alpha error 0.62, edge error 5.8.

## Entry

- `birefnet_cutout.py` -> `birefnet_cutout(image, *, model="birefnet-general",
  session=None) -> Image` (RGBA, native size preserved -- rembg's own
  contract). `session` is created via `rembg.new_session(model)` unless one is
  injected (reuse a warm session across many calls to avoid paying model-load
  cost per image).
- CLI: `--in <image> --out <png> [--model birefnet-general] [--report <json>]`.
- Missing `rembg` import, or any `--model` other than `birefnet-general`, is a
  LOUD error (`RuntimeError`/`ValueError`) -- no silent fallback to a
  different cutout method.

## Report schema

`ai_studio.image.birefnet_cutout_report.v1`:
`{schema, tool, model, device: "cpu-onnxruntime", seconds, in_size, out_size,
rembg_version}`.

## License

Recorded verdict, approved by the lead:

- `rembg` (the wrapper package this tool imports) -- **MIT**.
- The `birefnet-general` session's code AND weights -- **MIT**:
  `ZhengPeng7/BiRefNet`'s own repo LICENSE, and the `birefnet-general`
  checkpoint's Hugging Face model card states `license: mit`. rembg's
  `birefnet-general` session downloads an ONNX conversion of that exact
  checkpoint from rembg's own GitHub releases (`BiRefNet-general-epoch_244.onnx`).
- **NEVER substitute `briaai/RMBG-2.0`** (or any other look-alike BiRefNet
  checkpoint) for `birefnet-general` -- RMBG-2.0's weights are
  **non-commercially licensed**, unlike birefnet-general's MIT weights. This
  is enforced in code: `ALLOWED_MODELS = ("birefnet-general",)`, and any other
  model id raises a `ValueError` naming this exact prohibition.

## Model download

Weights auto-download on first use (~930MB, one-time; cached afterward) to
`U2NET_HOME` if set, else `~/.u2net` (rembg's own convention, honored
unmodified by this wrapper -- see `rembg.sessions.base.BaseSession.u2net_home`).

## Python deps

rembg, onnxruntime, Pillow (studio `.venv`; rembg pulls numpy/scipy/pooch/
scikit-image/pymatting transitively -- only rembg + onnxruntime are pinned as
top-level in `ai_studio/python/requirements.direct.txt`).

## Tests

- `birefnet_cutout_test.py` -- OFFLINE, no model download, no network:
  model-allowlist refusal (RMBG-2.0 rejected with the license message), CLI
  arg validation refusals (missing `--in`, forbidden `--model`), and a
  session-injection path that exercises rembg's REAL `remove()`/
  `naive_cutout()` compositing against a stub `predict()`-only session.
  (`.venv/Scripts/python.exe -m unittest
  ai_studio.assets.tools.image.birefnet_cutout.birefnet_cutout_test`).
- `birefnet_smoke.py`: runs the real model by hand. Its two images in
  `tmp/alpha_bench/` are not in the repository; put them there first.

## Timings

7-9 s per image on the CPU at native resolution (512x704 to about 1400x2000). The
first run also downloads the model, about 930 MB.
