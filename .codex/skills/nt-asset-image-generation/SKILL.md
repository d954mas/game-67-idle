---
name: nt-asset-image-generation
description: "Generate raster game art after source search, or when explicitly requested. Use nt-asset-workflow for intake and provenance."
---

# NT Asset Image Generation

Search the shared library and free CC0/OFL sources first, unless the user asked
for generation. Then generate, look at the result, and hand it to
`nt-asset-workflow`.

## Generate

In Codex, use the built-in image tool. Elsewhere run the Studio command, which
calls the official Codex CLI in a read-only sandbox on the lead's subscription:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/image/generate/generate.py --prompt "<subject and style>" --ref <style.png> --cut magenta --out tmp/<work>/<name>.png
```

- `--cut magenta|green` asks for a flat key background and removes it; choose the
  colour the subject does not contain. Without `--cut` the image stays opaque.
- `--ref` repeats. For a family of icons pass the game's own accepted icon as the
  style reference and keep the style text word for word the same.
- An image takes about 40 seconds. Independent ones may run in parallel, two or
  three at a time.
- `<name>.png.provenance.json` records the prompt, references, model and hashes.
- Do not send a raw request with the Codex login token, and do not run an agent
  CLI with its sandbox or permission checks switched off.

## Other cutouts

The key matte suits hard edges. The command prints a note when it finds soft
ones; `ai_studio/assets/tools/image/route/README.md` then says which tool fits
glow, thin detail, glass or a background without a key colour.

`ai_studio/assets/tools/image/README.md` lists the rest: region detection and
slicing for sheets, quantize, denoise and the quality gate.

## Game-use rules

- Generate the empty frame of a bar and draw the fill in the engine. Keep text
  and changing content out of slots, panels and buttons.
- Code-drawn SVG or shapes never replace a raster-art request.
- Open the result on a dark and a light background, then in the assembled game
  screen, before calling it ready.
- Show candidates to the lead on an Artifact page. Generation does not accept an
  asset: rejects stay in `tmp/`, and an accepted image enters the game with its
  provenance and license through `nt-asset-workflow`.
