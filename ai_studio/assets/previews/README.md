# Preview Pipeline

Thumbnails for the Asset Viewer. `Refresh previews` writes them to a cache, never committed:

```text
tmp/ai_studio/assets/previews/<source-id>/<asset-id>/preview.<ext>
tmp/ai_studio/assets/previews/<source-id>/<asset-id>/preview.json
```

It remakes the missing and stale ones of a source, models through Blender. A preview is
stale when `preview.json` does not match the source file's path, size and time. A model
whose row names its own `preview` is left alone.

The batch command renders many library models. It writes into the library itself, to the
pack's `previews/<asset_id>/`, and may correct the `preview` path of a row in
`assets.jsonl`. It skips existing pictures, so after editing a model add `--force`:

```powershell
node ai_studio/assets/previews/render_library_previews.mjs --source polypizza
node ai_studio/assets/previews/render_library_previews.mjs --pack survival-kit
node ai_studio/assets/previews/render_library_previews.mjs --all --limit 50
```

A palette-indexed model ships without a material: the game binds its palette or
atlas in code, so the GLB alone renders grey. Its asset row names that image in
`texture` (see `../manifests/README.md`), and every UV-mapped mesh without an image of
its own gets it: an image up to 128 px is a palette (clamped, nearest texel), a larger one
repeats with linear filtering.

`studio_env.hdr` lights both the Blender thumbnails and the 3D view in the browser, so they
match; `make_studio_hdr.py` rebuilds it.
