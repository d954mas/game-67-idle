# 3D Models And Textures

## Reuse first

```powershell
node ai_studio/assets/catalog/search.mjs --kind <model|texture|material> --query "<need>" --json
node ai_studio/assets/gallery/pull.mjs --ids <asset-id> --to <game>/assets --apply
```

If nothing fits, take a free CC0/OFL source, or make the model
in Blender (below). Store an accepted model or texture through intake so
the next game can reuse it.

## Blender

Build it your own way in headless Blender 5.2; `ai_studio/assets/tools/blender/`
has optional helpers, and its `production_lessons.md` says what went wrong before.

- Judge the model from the game's camera beside models the game already ships. A
  `blender_review.json` in the game holds that camera.
- Before handing it over, run the check. It reports holes, flipped or loose pieces,
  pivot and export faults; it does not judge looks, so look at the renders too:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/review.py <model.glb> --no-render
```

Characters:

- Start from a rigged, professionally made base, and swap the base rather than
  sculpting a pack mesh. If local fixes damage the whole, rebuild from a clean model.
- Judge in the game's pose, light and camera, and in motion, not in the bind pose.
- Keep human proportions; do not enlarge, raise or tilt a face to suit a high camera.
- A small textured face needs a flat face region, skin color kept in fully transparent
  texels, and normals bent up and forward so the light does not draw a dark beard.

## Meshy (paid)

Use the Studio Meshy client only when the lead explicitly asks for a generated
3D model in the current request and the search found no practical fit:

```powershell
node ai_studio/assets/tools/model/meshy/cli.mjs plan text-preview --prompt "<need>"
node ai_studio/assets/tools/model/meshy/cli.mjs balance
```

- Planning and balance checks are free. Review the plan with the lead before any
  paid run: it needs `--execute`, exact `--confirm-credits` and a
  caller-approved `--max-credits`. Never infer that approval from a general
  asset task.
- Start with the `draft` profile, inspect the untextured mesh, and refine only
  the accepted preview. With a strong reference, prefer image-to-3D over
  repeated text attempts. Never launch several candidate tasks speculatively.
- Outputs stay in `tmp/ai_studio/assets/meshy/` with provenance until reviewed.
  Profiles and the paid gate: `ai_studio/assets/tools/model/meshy/README.md`.

## Conversion

Prefer a vendor-shipped `.glb`. Convert OBJ/MTL/FBX only when the source license
and material data are clear, and record any normal or material compromise:

```powershell
blender --background --python ai_studio/assets/tools/conversion/obj_to_glb.py -- tmp/model_exports tmp/model.obj
```

Models of one pack often share an atlas: keep it once per pack instead of
embedding a copy in every model.

## Textures

- State the usage before accepting: tileable surface, texture for one model
  (name its UV assumption), decal, or a map set with the role of each map.
- Audit a repeated surface and look at the 2x2 preview: a seamless texture can
  still be visibly repetitive.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/textures/audit_tileable_texture.py --source <texture.png> --preview <texture_2x2.png> --json-output <audit.json> --report <audit.md>
```

- Record the edits made: resize, crop, seam fix, color grade, normal generation,
  packing.

## Into the game

Pack meshes with a stream layout that matches the mesh shader; a working example
is `ai_studio/feature_testing/consumer/src/build_packs.c`. Inspect a
multi-primitive or multi-material GLB before claiming it is integrated: each
primitive needs its own mesh and material. A color-only model uses a neutral
white texture plus the material color.

A successful pack is not integration. The evidence is the model visible in the
game path that will ship.
