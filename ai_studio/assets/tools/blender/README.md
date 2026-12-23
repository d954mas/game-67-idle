# Blender Tools

Shared Blender and GLB tooling for every game: a headless runner, a `bpy`/GLB
library, review renders and cards, and advisory checks. The tools exist to make
iteration faster; use what helps and write game code only for the shapes
themselves. What six games learned, and which tool answers each lesson:
[production_lessons.md](production_lessons.md).

Commands below run from the Studio root with the Studio venv
(`node ai_studio/dev_environment/python_run.mjs <script> ...`; plain `python`
works too when numpy and Pillow are installed). Anything that starts Blender must
run outside the agent sandbox, which blocks `.exe` launches.

## Quick Path

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/assets/tools/blender/review.py `
  <game>/assets/models/crate.glb <game>/assets/models/lamp.glb --out tmp/review
```

From a game repo the same command works with paths relative to that repo (folders and
`*.glb` globs expand). In the agent sandbox, which blocks Blender, add `--no-render`.

One call renders front, right and ¾ views (beauty, clay, wire), runs every
applicable check and writes `tmp/review/<stem>/card.png` per model: views,
triangle/vertex/material/texture counts, size, and the check findings; the terminal
prints each finding with a fix hint.

Speed: the first render starts a warm Blender server (`blender_server.py`) that later
renders reuse; it exits after 30 idle minutes, and `--cold` skips it. One model is about
2 s warm (8–9 s for the very first call, which starts the server); each extra model in
the same call adds about 1–1.6 s (nine 768 px images; less with `--size 512`); checks take
milliseconds, clip checks about 1 s for 50+ clips.

What it shows beyond the plain views:

- `--beside approved.glb shipped_neighbour.glb` renders the model next to references at
  true scale and shared framing, as the first row of the card. Style misses cost more
  than any technical defect, so this is the row to judge first.
- Animations get a filmstrip on a floor with a grid and contact shadow: 8 even frames over
  each animation that has findings (or the first one when all are clean), plus a frame at
  every moment a clip check reports (foot slide, pops, soles under the floor), outlined red
  with the check name. `--filmstrip N`, `--max-filmstrips`, `--max-poses`, `--pose-size`.
  A clip-only file (`--clip-model body.glb`) skips the rest-pose grid and shows the motion.
- When `mesh_check` finds inverted shells or flipped faces, a `facing` pass is added: back
  faces render red, so the defect is visible on the card, not only listed.
- `--game-camera '{"height":1.8,"behind":2,"pitch":16,"fov_y":55}'` adds the game's view;
  `--game-crop shot.png` puts the in-game screenshot on the card; `--turntable 8`;
  `--animation Walk --time 0.4` poses the model; a clip-only file plays on its body with
  `--clip-model body.glb`.
- With a game camera the grid gets `game_angle`: the game's pitch, yaw and FOV fitted to the
  model (the literal `game` view, where a small prop is a dot, is available via `--views`).
  The camera may be orthographic: `{"ortho": true, "ortho_half_height": 10.27, ...}`.
- Match what the runtime does to the mesh: `--model-scale 0.5`, `--atlas palette.png` (a
  palette the game binds at runtime), `--tint "#c03020"`; references take `path@scale` or
  `{"path", "scale", "atlas", "tint"}` entries in `beside`.
- `-r` walks folders recursively; files with the same name from different folders get
  parent-prefixed output folders.
- Checks: `--pivot floor|floor-center|center|top`, `--contacts contract.json`,
  `--profile volume`; pieces loose from the model, holes the camera looks into and flipped
  pieces are always looked for; `--floating` also checks what each mesh node stands on; `--no-render` for checks only; `--strict` to exit 1 on
  high findings.

### Game presets

Put a `blender_review.json` in the game root or any asset folder; the nearest one wins, and
`review.py model.glb` then reviews "the way this game looks" without flags. Any option above
plus check settings, paths relative to the file:

```json
{
  "game_camera": {"height": 1.8, "behind": 2.0, "pitch": 16, "fov_y": 55},
  "beside": ["approved/crate_v3.glb", "../env/barrel.glb"],
  "pivot": "floor",
  "size": 512,
  "mesh_check": {"profile": "volume"},
  "clip_check": {"slide": 0.04}
}
```

Per-file rules go in `files`, matched against the file name or its path relative to the
preset; later rules win:

```json
{
  "pivot": "floor-center",
  "floating": true,
  "contact_check": {"ignore": ["*_glow*", "*_glass*"]},
  "files": [
    {"match": ["door_*.glb", "gate_*.glb"], "pivot": "floor"},
    {"match": "*_glow*.glb", "floating": false}
  ]
}
```

Check options that name files (`reference_rig`, `contract`, `model`) are relative to the
preset too. Parts a game draws without back-face culling can be declared with
`"mesh_check": {"double_sided": ["*hoop*"]}` (materials with glTF `doubleSided` count
automatically), so their winding is reported as info.

Order: presets < `--config` < flags. `--preset file` or `--no-preset` override the lookup.
Clip presets can mark clips where the body is held by someone else:
`"clip_check": {"airborne": ["carried*", "thrown*"]}`, and record accepted motion with its
reason so it stays in the report as info instead of asking for a fix every run:
`"clip_check": {"accept": [{"animation": "PunchCharged", "check": "pop", "reason": "the strike"}]}`.

### Review from a build script

A build script running in Blender can review what it just built without a second Blender
start or a re-import:

```python
from ai_studio.assets.tools.blender.lib import bpy_scene as S, review_live

S.reset_scene()
S.box("Crate", size=(1, 1, 1), anchor="bottom", material=S.palette_material("Wood", "#8a5a33"))
print(review_live.review_scene("tmp/review/crate", name="crate"))  # GLB, renders, checks, card
```

## Tools

| Tool | What it does |
|---|---|
| `run_blender.py <script.py> -- <args>` | Finds Blender (`--blender`, `$BLENDER`, PATH, installed versions with 5.2 first), runs the script headless with `--factory-startup`, the Studio root on `sys.path`, exit code on Python errors, timeout and optional `--log`. `--which` prints the executable. |
| `render_views.py` (inside Blender) | Views `front back left right top three_quarter game turntable` × passes `beauty clay wire silhouette` (clay and silhouette in Workbench for speed, `--eevee-passes` for the HDR look), fitted framing, `--beside` lineup, `--poses Clip@seconds`, `--clip-source` to play a clip file on the model, `views.json` with model stats; several `--model` files in one run. `render_objects(objects, job)` renders the current scene in-process. |
| `review_card.py` | Composes the card from `views.json` and check reports (Pillow, no Blender). |
| `review.py` | Checks + batched renders + cards, presets, lineup, pose frames, as above. |
| `blender_server.py start\|status\|stop` | Warm Blender for `run_blender.py`: about 0.05 s per script instead of 1.6 s, fresh factory scene per job, Studio and game modules reloaded per job, exits after `--idle-minutes` (30). `run_blender.py --server` starts it, `--cold` bypasses it, `NT_BLENDER_SERVER=0` disables it. Busy or stale servers fall back to a cold start. |
| `lib/review_live.py` | Inside Blender: `review_scene(out, objects=None, name, job, export_preset)` exports, renders, checks and composes the card in the running Blender. |
| `bench_checks.py` | Times every check over GLB files or folders (`--json-dir` to diff reports, `--profile N` for hotspots). |
| `mesh_check.py` | Welded topology: open edges, non-manifold, miswound and degenerate faces, duplicates, components, inside-out shells, visible holes in nearly closed shells, optional `--tri-budget`. Profiles `auto`, `volume`, `surface`. |
| `glb_check.py` | Export contract: finite data, unit normals, triangles, URIs, JPEG, texture policy, COLOR_0 encoding, pivot rule with bounds and bounds centre, joint limit, skin weights (≤ 4 influences, sums, unweighted vertices, inverse binds), `--reference-rig`. |
| `contact_check.py` | Contract pairs (`moving`, `receiver`, `direction`, `window`) with an automatic negative control per pair, ground supports, `--floating` for mesh nodes hanging in the air, or `--detached` for pieces, inside joined meshes too, that touch neither the model nor the floor. |
| `clip_check.py` | Per clip: non-finite or non-positive keys, pops, teleports, planted-foot slide, soles under the floor, optional loop seam; limits scale with model height. `--model` plays clip-only files on a model. |
| `retarget.py` | Humanoid clips onto another skeleton without Blender: maps detected from joint names (`retarget_maps/`), world-space rotation transfer that holds for T-pose, A-pose and turned rigs, hips scaled by hips height, leg IK onto the source ankles, optional `--foot-lock`, `--in-place`, `--untwist`, `--ground`; writes the target with the clips or a clip-only file and runs `clip_check` on it. Core: `lib/retarget.py`. |
| `clip_fix.py` | Repairs clips in a GLB without Blender, other clips byte-identical: `--ground` lifts the root where the skinned body sinks under `--floor` or a `--baseline` idle (`lib/clip_ground.py`), `--foot-lock` pins planted ankles with two-bone IK, thigh/shin/foot keys only, stamped so a rerun is a no-op (`lib/clip_lock.py`); `--loop` for cycles; passes repeat until the file stops changing. |
| `lib/glb.py` | Read, pose, skin and write GLB with numpy, no Blender: `Glb.load`, `parts`, `posed_world`, `skinned_positions`, `GlbBuilder`. |
| `lib/color.py` | sRGB/linear/hex conversion; `PaletteAtlas` rows that raise when full and keep alpha above the engine refill threshold; PNG writer for Blender. |
| `lib/bpy_scene.py`, `lib/bpy_io.py` | Inside Blender: scene reset, palette and vertex-colour materials, closed bmesh primitives, axis helpers, bounds, 4.x/5.x compatibility; GLB import and export presets (`static`, `skinned`, `animated`) with pivot rules and an export report. |
| `lib/motion.py` | Foot contacts, foot lock, slide, twist removal, two-bone IK. |
| `lib/studio_root.py` | Finds the Studio checkout from any game repo or feature workspace (`NT_STUDIO_ROOT` overrides). |

Checks print findings with a fix hint and exit 0; `--strict --fail-on
high|medium|low` turns them into a gate. Every threshold is a flag or a
`--config` JSON key (flat, or nested under the tool name).

Severity follows what a player can see, not geometric purity: medium and high are kept for
defects that change pixels in the game (winding measured as the share of the silhouette lost to
back-face culling from game-like views, duplicates that can z-fight, clips that sink or slide
for long enough at the game's scale). Topology that produces no pixels (non-manifold edges,
zero-area faces, exact duplicates, reversed twin faces) is low or info. A tool finding is a
hint: confirm it on the card before changing an asset.

Check only what the game ships: a root preset key `"shipped"` names the build's own lists
(pack inputs, pack plans, depfiles, or the source that lists packed assets), and `review.py`
skips every `.glb` they do not mention (`--all-files` checks everything):

```json
{"shipped": "build/native-debug/*/packs/*.plan"}
```

A game script that runs inside Blender imports the library directly:

```python
from ai_studio.assets.tools.blender.lib import bpy_io, bpy_scene as S

S.reset_scene()
crate = S.box("Crate", size=(1, 1, 1), anchor="bottom", material=S.palette_material("Wood", "#8a5a33"))
print(bpy_io.export_glb("tmp/crate.glb", [crate], preset="static"))
```

## Retarget

Look for a clip in the library first (`catalog/search.mjs --query "<action> animation"`):
its Mixamo-skeleton packs cover most locomotion and combat basics. What it lacks is
authored in Blender on the character's own rig. Open the review card before handing a
clip on: the checks catch foot slide, pops and soles under the floor, not a wrong or
lifeless pose. A clip enters a game through asset intake and stays bound by the licenses
of both the character and the source clip.

```powershell
python retarget.py --source clips/*.glb --target body.glb --out body_clips.glb --foot-lock
python retarget.py --source walk.glb run.glb --source-rig rig.glb --target body.glb --out-dir out --output clip
python retarget.py --list-maps --target body.glb      # which map names the rig, and what it misses
```

A clip file that carries its skeleton (Mixamo, Meshy, most exports) is its own source rig;
`--source-rig` covers clip files keyed by node name against a separate rig. One line per clip
reports mapped joints, scale, foot slide before and after the lock, the `clip_check` drift and
lowest sole, and seconds (tens of milliseconds per clip). `--report r.json` keeps it all.

Method (`lib/retarget.py`, numpy only, also importable inside Blender): each mapped target joint
takes its source joint's world rotation change from the source rest, after a constant rest
alignment. Both rests are put in one body frame (left, up, forward), so facing and Z-up exports do
not matter. The torso aligns rest to rest; upper arms and thighs align bone direction plus the
elbow/knee bend plane (or the parent's roll when a rest limb is nearly straight), forearms and hands
add the thumb side, so a different rest palm becomes forearm twist rather than a rolled shoulder;
feet and toes align their horizontal heading only, which keeps the target's own foot pitch. A constant translation key on a non-root joint is taken as that joint's
true rest. Hips move by the source displacement times the hips-height ratio; the legs then reach
the source ankles mapped the same way (`--no-leg-ik` copies rotations only), which matters for
cartoon legs. `--foot-lock` pins planted ankles with `lib/motion` (contacts, ramped plan, two-bone
IK); for clips authored in place pass `--speed` so plants are found in the moving frame. Unmapped
target joints keep their rest and are not keyed.

Maps are data: `retarget_maps/<id>.json` lists canonical joints (`hips`, `spine`, `chest`,
`spine_mid`, `neck`, `head`, `<side>_shoulder|upper_arm|lower_arm|hand|upper_leg|lower_leg|foot|toe`,
optional fingers `<side>_<thumb|index|middle|ring|little><1-3>`, and the landmarks `head_end`,
`<side>_hand_end`, `<side>_toe_end`) with node-name aliases; the first alias a rig has wins,
namespaces such as `mixamorig:` are ignored. Detection picks the map that misses fewest core joints,
then names most. Bundled: `mixamo`, `npc35`, `hero17`, `rgpoly`, `soma`, `ual`, `rigify`. A new rig
family needs one JSON file and a look at its card.

Check the result on a card: `python review.py out.glb` (clip-only: `--clip-model body.glb`).

## Scene Audit

`blender_scene_audit.py` checks a saved `.blend` instead of a GLB: every evaluated mesh and
every modifier stage (degenerate faces, open edges on volumes, non-manifold or duplicate faces),
plus camera and unit settings. Use it when booleans or bevels are stacked and the GLB check
cannot tell which modifier broke the mesh.

```powershell
& $blender --background $scene --python ai_studio/assets/tools/blender/blender_scene_audit.py -- `
  --output tmp/blender-audit.json --prefix Hero_ --camera-name CAM_Master --focal-mm 160
```

Set the object property `audit_topology` when the guess is wrong: `volume` (watertight),
`surface` (open on purpose) or `skip` (a helper that never ships).

## Vertex Colour Bake

`vertex_color_bake.py` moves a sourced model's colour out of its texture and
into `COLOR_0`. Free CC0 models normally carry colour in one shared palette
atlas; a game that draws vertex colour with no textures imports such a model
grey, which is why an otherwise usable model gets rejected and rebuilt by hand.

The tool is one file with three entry points over one pipeline, so the panel and
the command produce a byte-identical GLB from the same parameters.

### Install the add-on

Edit > Preferences > Add-ons > the dropdown > Install from Disk, pick
`ai_studio/assets/tools/blender/vertex_color_bake.py`, enable
`AI Studio Vertex Colour Bake`. The panel is View3D > sidebar (`N`) > AI Studio.
Blender copies the file, so re-install after the repository copy changes.

### Bake headlessly

```powershell
& $blender --background --factory-startup `
  --python ai_studio/assets/tools/blender/vertex_color_bake.py -- `
  --input <sourced.glb> --output <game>/assets/models/environment/park_bench.glb `
  --height 1.55 --pivot floor `
  --report tmp/vertex_color_bake/park_bench.json `
  --proof tmp/vertex_color_bake/park_bench_proof.png
```

Accepted sources are `.glb`, `.gltf`, `.fbx` and `.obj`. Omitting `--input`
bakes the open scene, which is how a `.blend` opened by Blender's own arguments
is converted.

Parameters:

- `--height` metres, measured on the game's Y axis; `0` keeps the source size.
  The scale is always uniform, because a non-uniform one leaves the exported
  normals off unit length.
- `--pivot floor|center|top|keep` plus `--pivot-offset X,Y,Z` in game Y-up
  metres. The pivot is the model point that lands on the origin, so a grip point
  is `--pivot floor --pivot-offset 0,<grip height>,0`.
- `--yaw` degrees around the game's up axis.
- `--sample face|corner` and `--filter nearest|bilinear`. `face` samples the UV
  centroid of each polygon and paints the whole face with it, which is what a
  flat palette fill needs. `corner` samples every loop, which follows a texture
  that actually varies across a face.
- `--report` writes what came in, which material became which fills, the
  resulting bounds and counts, and the contract audit.
- `--proof` renders the same geometry twice from one camera, textured and then
  vertex-coloured, and reports the pixel difference between them. Both passes
  use flat Workbench shading and the Standard view transform, so a correct sRGB
  decode makes the halves identical and a wrong one shows as a colour shift.

### Check a shipped file

The audit half needs no Blender:

```powershell
python ai_studio/assets/tools/blender/vertex_color_bake.py --audit <shipped.glb>
```

It requires one node with an identity transform, one mesh with one primitive,
`POSITION`/`NORMAL`/`COLOR_0` with colour as float RGBA in `0..1`, unit normals,
and no images, textures or external URIs.

### Limits

- Colour follows Principled/Emission base colour through image textures, RGB
  constants, existing colour attributes and constant multiply mixes. Any other
  node graph falls back to the material's viewport colour and says so in the
  report, as `"source": "fallback"` with a reason.
- Alpha is always `1`. Cutout foliage that relies on texture alpha loses its
  holes and needs real geometry.
- One output object. Split a kit into separate GLBs by running the tool once per
  source file.
- The grip pivot is a number the caller supplies; nothing infers it from
  geometry.

## Pack a GLB into a game

- The stream layout must match the mesh shader. A working example:
  `ai_studio/feature_testing/consumer/src/build_packs.c`.
- Each primitive of a GLB needs its own mesh and material, so look inside a file with
  several of them first.
- A model with colour only takes a neutral white texture and the material colour.

## Validation

```powershell
node ai_studio/studio.mjs verify --domain assets
node ai_studio/architecture_map/validate_map.mjs --strict
```

`verify --domain assets` runs every `test_*.py` here and in `lib/` while files in this
folder are uncommitted, and always with `--release`. A single file:
`node ai_studio/dev_environment/python_run.mjs -m unittest ai_studio.assets.tools.blender.test_glb_check`.
The library, check and card tests need no Blender. `test_bpy_tools.py` and the bake
tests start Blender and skip when none is found.

The bake tests build their own palette-atlas model, so they need Blender: set
`BLENDER` when it is not in `C:\Program Files\Blender Foundation` or on `PATH`.
They assert that each flat fill comes back as the source colour, that the export
passes the contract, and that the panel and the command line write the same
bytes.
