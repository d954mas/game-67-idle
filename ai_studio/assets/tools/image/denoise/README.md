# image/denoise — light median denoise (RGB only)

Deliberately simple median-filter denoise for noisy AI art: no ML restorer, no
opencv/skimage. Its sibling is `../quantize/`.

## Entry

- `denoise.py` -> `denoise_image(image, strength) -> (Image, stats)` — `strength`
  is 1, 2, or 3, mapped to a median-filter pass ladder on RGB ONLY: 1 = one 3px
  pass, 2 = two 3px passes, 3 = one 5px pass. The alpha channel is split out
  BEFORE filtering and reattached byte-identical afterward — it is NEVER
  filtered (the halo law: a keyed/soft edge's alpha must stay exactly what the
  keyer produced).

CLI: `--source <png> --out <png> --strength 1|2|3 [--report <json>]`.

## Report schema

`ai_studio.image_tools.denoise_report.v1`: `{schema, source, strength, changed_pixel_pct}`
— `changed_pixel_pct` is the % of pixels whose RGB moved (0% on a flat image:
nothing to denoise).

## Python deps

numpy, Pillow (studio `.venv`).

## Tests

`denoise_test.py`
(`.venv/Scripts/python.exe -m unittest ai_studio.assets.tools.image.denoise.denoise_test`).
