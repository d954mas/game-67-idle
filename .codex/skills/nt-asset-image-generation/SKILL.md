---
name: nt-asset-image-generation
description: "Generate or cut out raster game art: icons, sprites, characters, illustrations, backgrounds, UI frame images, effect sprites. Also slice a sheet. Not for UI layout, screenshots, store covers or finding ready assets."
---

# NT Asset Image Generation

## Order

1. Choose the cutout before the prompt: it decides how the image is generated.
2. One image: make two or three variants, each with its own `--out`. A set in one style:
   make one sample first, show it to the lead, and generate the rest after a yes, with
   the sample as `--ref`.
3. Look at the result on a dark and a light background, then in the game's own screen.
4. Show candidates to the lead on an Artifact page. Delete the rejects after the
   choice; an accepted image enters the game through `nt-asset-workflow`.

## Generate

The Studio command calls the official Codex CLI in a read-only sandbox on the lead's
subscription:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/image/generate/generate.py --prompt "<subject and style>" --ref <style.png> --cut magenta --out tmp/<work>/<name>.png
```

- `--cut magenta|green`: hard edges. Asks for a flat key background and removes it;
  choose the colour the subject has nothing close to, so green for violet or neon pink.
  Without `--cut` the image stays opaque.
- `--cut plates`: hair, fur, glow, smoke, and glass the background shows through. Makes
  the subject on white and again on black, so it costs two generations.
- `--aspect 16:9` sets the shape, 1:1 by default. The model picks the pixel size; scale
  down afterwards.
- `--ref` repeats; give it the finished `<name>.png`. Across a set keep the style text
  word for word the same, and let it describe drawing only: a material or a colour named
  there gets onto every item.
- An image takes about 40 seconds. Run at most two at a time. Error 429 is the
  subscription's request limit: wait, do not retry at once.
- `<name>.source.png` is the picture before the cut: give this one to the sheet and cutout
  tools. `<name>.png.provenance.json` records the prompt, references, model and hashes.
- Do not send a raw request with the Codex login token, and do not run an agent
  CLI with its sandbox or permission checks switched off.

Codex may use its built-in image tool instead: ask for the same flat key background, cut
it with `ai_studio/assets/tools/image/alpha_matte/key_matte.py`, and write the prompt and
model down for the provenance.

Cutting an image that already exists: `ai_studio/assets/tools/image/route/README.md`.
Sheets, colours and noise: `ai_studio/assets/tools/image/README.md`.

## What to ask for

- No cast shadow under an object: it picks up the key colour. The game adds the shadow.
- An empty frame for a bar; the engine draws the fill. No text and no changing content
  in slots, panels and buttons.
- For a slice9 image, plain edges and centre: they stretch. Ornaments, gems, plaques and
  locks are separate images laid on top.

Tight gutters, key colour baked into the art or a part cut by the edge are faults of the
source: regenerate it instead of repairing each slice.

## Before the pack

- Record crop rectangles, pivots, trim and slice9 margins in a manifest, so a command can
  rebuild the outputs.
- Give a slice9 image a content safe area and a minimum size, and check it in the
  smallest supported layout.
