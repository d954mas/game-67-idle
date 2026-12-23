# image/corridorkey — neural cutout for soft edges

`node ai_studio/assets/tools/image/corridorkey/corridorkey_cutout.mjs --image <in.png> --out <out.png>`

Cuts one image off a flat green background and keeps feathers, sparks and glow
that the key matte loses. Any other background except magenta is refused.

Magenta works by rotating the hue 180 degrees to green and back (`hue_shift.py`),
because the model has weights for green and blue only. The rotation keeps brightness,
so dark subjects stay dark: colour error 2.0 dE, against 2.7 with the blue weights and
9.2 with an RGB inversion. It suits soft edges, but a wide glow mixed with magenta keeps
a pink ring: generate such art with `../generate/generate.py --cut plates` instead.

It does not replace the key matte for hard edges, and it cannot cut a grey background.
One image takes about 13-16 s, most of it loading the model; the key matte takes under
0.3 s.

The model lives outside the repository (`corridorKeyRoot` in the Studio config)
and needs an NVIDIA GPU. `../../video/matte/matte.mjs` owns the invocation, the
version pin and the licence note.

Tests: `hue_shift_test.py` and `corridorkey_cutout.test.mjs`, without the GPU.
