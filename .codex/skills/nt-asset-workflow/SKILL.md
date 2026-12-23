---
name: nt-asset-workflow
description: "Source, model in Blender, import, prepare, promote, or validate game assets and licenses through the Studio asset library. Use for asset manifests and viewer workflows."
---

# NT Asset Workflow

1. Search the library, then free CC0/OFL sources, before making or generating anything:

   ```powershell
   node ai_studio/assets/catalog/search.mjs --query "<need>" --kind <model|texture|material|audio|font|ui> --json
   ```

   Search reads the generated index; add `--refresh` only when files changed. To look
   at the assets, start the site and open `http://127.0.0.1:8765/asset_viewer/`:

   ```powershell
   powershell.exe -NoProfile -ExecutionPolicy Bypass -File ai_studio/studio_shell/start_site_windows.ps1 -Restart -Open
   ```

2. Settle the license before moving a file: `ai_studio/assets/licenses/README.md`.
   Paid and account-gated files have their own path in `ai_studio/assets/intake/README.md`.
3. Bring it in: into the library through `ai_studio/assets/intake/README.md`, from the
   library into a game through `ai_studio/assets/gallery/README.md#commands`. A game
   ships its own copy in its asset root and never loads from the library.
4. Prepare it: models and textures in [3d-models.md](references/3d-models.md), clips and
   retargeting in `ai_studio/assets/tools/blender/README.md#retarget`, sound in
   `ai_studio/assets/tools/audio/README.md`, raster art and cutouts through
   `nt-asset-image-generation`.
5. After a conversion, check that textures, UVs and material assignments survived.
6. Judge it in the running game, at the game's camera and gameplay size: a material must
   not vanish or turn into noise there, and front and side faces must still read as one
   surface. A preview or a successful pack is not acceptance.

Report the accepted files, their license and provenance, the evidence from the game and
what is left to prepare or integrate.
