# 3D Models And Textures

## Blender

Build it your own way in headless Blender 5.2; `ai_studio/assets/tools/blender/`
has optional helpers, and its `production_lessons.md` says what went wrong before.

- Judge the model from the game's camera, beside models the game already ships and at
  their scale. `blender_review.json` in the game holds that camera; without one pass
  `--game-camera`.
- Before handing it over, run the review. It reports holes, flipped or loose pieces,
  pivot and export faults, and renders the views; the looks are yours to judge:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/review.py <model.glb> --beside <shipped.glb> --out tmp/review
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
- One paid task at a time; never several candidates to choose from.
- Profiles, stages and where the results go: `ai_studio/assets/tools/model/meshy/README.md`.

## Conversion

Prefer a vendor-shipped `.glb`. Convert OBJ/MTL/FBX only when the source license
and material data are clear, and record any normal or material compromise:

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/run_blender.py ai_studio/assets/tools/conversion/obj_to_glb.py -- <out-folder> <model.obj>
```

Models of one pack often share an atlas: keep it once per pack instead of
embedding a copy in every model.

## Textures

- State the usage before accepting: tileable surface, texture for one model
  (name its UV assumption), decal, or a map set with the role of each map.
- Audit a repeated surface and look at the 2x2 preview: a seamless texture can still be
  visibly repetitive.

  ```powershell
  node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/textures/audit_tileable_texture.py --source <texture.png> --preview <texture_2x2.png>
  ```

- Record the edits made: resize, crop, seam fix, color grade, normal generation,
  packing.
