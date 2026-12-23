# BiRefNet cutout

For a ready image on an arbitrary background, with no key colour and no plate pair. When
either exists, `../route/README.md` names a better method.

```
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/image/birefnet_cutout/birefnet_cutout.py --in <image> --out <png>
```

7-9 s per image on the CPU at native resolution. The first run downloads the model, about
930 MB, to `U2NET_HOME` or `~/.u2net`. In code, pass one `session` to many
`birefnet_cutout()` calls so the model loads once.

It gives a mask and does not clean the edge colour.

- Strong: opaque art on a busy background (alpha error 0.62).
- Weak: glow (13.72) and fur (5.58); use CorridorKey or a plate pair.
- Weak: flat line art on a busy background (9.92 against 3.95 for `isnet`): the model
  learned from photographs.

## License

Approved by the lead. `rembg` is **MIT**, and so are the code and weights of
`birefnet-general`: the `ZhengPeng7/BiRefNet` repository and its model card. `rembg`
downloads an ONNX conversion of that checkpoint, `BiRefNet-general-epoch_244.onnx`.

**Never substitute `briaai/RMBG-2.0`** or another look-alike checkpoint: its weights are
**non-commercial**. The code accepts only `birefnet-general`.

`birefnet_cutout_test.py` runs offline. `birefnet_smoke.py` runs the real model by hand and
needs two images in `tmp/alpha_bench/` that are not in the repository.
