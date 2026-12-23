---
name: nt-asset-workflow
description: "Find, model in Blender, license, import or pack a game asset: 3D model, character, animation, texture, sound, music, font. Use before making or downloading one. Not for generated 2D art."
---

# NT Asset Workflow

1. **Know what the game accepts.** Read its pack builder and material list: primitives per
   mesh, UVs, atlas, scale and pivot. A raw library file often breaks the build.
2. **Search** the library, then free CC0/OFL sources, before making anything. Fonts:
   `ai_studio/assets/fonts/` first.

   ```powershell
   node ai_studio/assets/catalog/search.mjs <words> --kind <model|texture|material|audio|ui>
   ```

   Add `--refresh` only when files in the library changed. Judge by the preview, not by
   the name.
3. **Settle the license** before moving a file: `ai_studio/assets/licenses/README.md`.
4. **Bring it in.** A game ships its own copy and never loads from the library.
   - From the library: pull it (`ai_studio/assets/gallery/README.md#commands`).
   - Found or bought: through intake (`ai_studio/assets/intake/README.md`), then pull.
     Accept and pull copy one file, so make one self-contained GLB first.
   - Made by you: into the game's `assets/packs/<pack>/` with `origin: mine`. If another
     game could use it, store a copy through intake with `--origin mine`.
5. **Prepare the game's copy.** Models and textures: [3d-models.md](references/3d-models.md);
   clips: `ai_studio/assets/tools/blender/README.md#retarget`; sound:
   `ai_studio/assets/tools/audio/README.md`; raster art: `nt-asset-image-generation`. After
   a conversion check that textures, UVs and materials survived.
6. **Register it.** The game's release audit wants license, origin, provenance, `sha256`
   and `bytes` in the asset's row, and a line in `assets/release_inputs.json`:
   `ai_studio/assets/manifests/README.md#game-release-inputs`. After editing a pulled file
   update its `sha256` and `bytes`.
7. **Judge it in the running game**, at the game's camera and gameplay size: a material must
   not vanish or turn into noise there, and front and side faces must still read as one
   surface. A preview or a successful pack is not acceptance.

Report the accepted files, their license and provenance, the evidence from the game and
what is left to prepare or integrate.
