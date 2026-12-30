# Install garment cloth

## Link

After adding the engine and defining the consuming target, link `garment_cloth` in place (and optionally
`garment_cloth_debug` for debug/lab targets that draw overlays). The target exports its C headers and
`FEATURE_GARMENT_CLOTH=1`.

```cmake
set(GARMENT_CLOTH_DIR "${GAME_REPO_ROOT}/features/garment-cloth")
add_subdirectory("${GARMENT_CLOTH_DIR}" "${CMAKE_BINARY_DIR}/garment-cloth")
target_link_libraries(game PRIVATE garment_cloth)
# Optional, for debug/preview targets only:
target_link_libraries(game_debug PRIVATE garment_cloth_debug)
```

Record the feature source and version from `feature.json` in the consuming game's `dependencies.json`.

## Author an outfit

The render model labels cloth vertices with the float attribute `_CLOTH_PIECE` (unique positive integer per piece; 0 or
absent is not cloth) and skins them on the body's joints. Each outfit lives as three minimal files under
`content/garments/`: `<outfit>.py` (authoring recipe), `<outfit>.colliders.json` (fitted body cones), and
`<outfit>.cloth.glb` (cooked sidecar).

```python
from garment.outfit import Outfit

o = Outfit(__file__, GAME, "assets/coat.glb", body="assets/coat.body.glb",
           fabrics="content/fabrics.json", clips="assets/clips/animations.manifest.json",
           colliders="content/garments/coat.colliders.json",
           sidecar="content/garments/coat.cloth.glb", inertia=(0.45, 0.35), seated=["sit"])
coat = o.piece("coat", 1, "wool")
coat.create("cloth", 240)
coat.pin_bound(0.1)
coat.gradient(rate=0.3, cap=0.08)
coat.weights_transfer(coat.render.surface(), nearest=4)
coat.follow_body()
o.corrective("sit", clip="sit", t=2.0)
o.write()
```

Run `python content/garments/coat.py` to build `<outfit>.cloth.glb` (set `GARMENT_REBAKE=1` to force re-baking cached
correctives). Fit body colliders with `garment.colliders.fit`, and run G1–G11 verification with `garment.verify`.

## Cook

`garment.cook.cook(outfit_id, sidecar_bytes, model, fabrics, colliders, inertia)` builds the Blob v6 bytes, `_GARMENT`
render binding streams and cook report; `garment.cook.stage_model(model_path, streams)` injects `_GARMENT` into the
staged GLB:

```python
from garment import cook as CK, mesh as M

model = M.RenderModel(model_path)
blob, streams, report = CK.cook("coat", sidecar_path.read_bytes(), model, fabrics, colliders, (0.45, 0.35))
staged_path.write_bytes(CK.stage_model(model_path, streams))
```

The cook path is read-only and requires no DLLs or receipts. Add `blob` to the asset pack with `nt_builder_add_blob`.

## Load a cooked outfit (zero-alloc view)

Declare the blob with the outfit's model and view it in place into a caller-owned `GarmentView` once it is ready. The
game links `nt_blob` and `nt_resource`, starts `nt_blob` and registers it for `NT_ASSET_BLOB` before it assigns from a pack (`features/audio-core/INSTALL.md`
shows the calls). Keep the blob alive and immutable while the view or any actor bound to it is in use:

```c
#include "blob/nt_blob.h"
#include "resource/nt_resource.h"
#include "garment/garment.h"

/* A blob handle is generational, so a new winner arrives under a new id. */
uint32_t winner = nt_resource_is_ready(resource) ? nt_resource_get(resource) : 0;
if (winner != outfit->winner) {
    if (outfit->set) {
        garment_actor_clear(&wearer->actor);
        outfit->set = NULL;
    }
    outfit->winner = winner;
    if (winner) {
        const nt_blob_view_t blob = nt_blob_read((nt_blob_t){winner});
        outfit->set = garment_view(blob.data, blob.size, &outfit->view_storage);
    }
}
```

A Blob v6 payload requires 4-byte alignment (engine blob payloads satisfy `malloc` alignment). An outfit cooked without
cloth views as `NULL`.

## Simulate a wearer

Keep a zero-initialized `GarmentActor` per wearer and share the outfit's `const GarmentSet *`. Once per animation update
pass the final model-space pose, world transform, elapsed seconds and world convexes:

```c
#include "garment/garment.h"

static const ClothConvex floor = {.plane_count = 1, .planes = {{0, 1, 0, 0}}};
const GarmentInput in = {.pose = pose, .world = world, .dt = dt, .reset = placed_anew, .render = true,
                         .convexes = &floor, .convex_count = 1};
if (garment_actor_update(&actor, outfit, rig, &in)) {
    draw_garment_surface(actor.palette, actor.palette_count);
}
```

Set `measure = true` only when reading `actor.stats` constraint metrics (labs, probes, tests). Set `reset = true` on
the first frame and whenever the wearer is placed anew (seated, cut, teleported). Pass `corrective_weight` indexed via
`garment_set_corrective(set, name)`. Call `garment_actor_clear(&actor)` when releasing the wearer.

## Simulate a surface directly

```c
#include "garment/garment.h"

static float x[CLOTH_VERTICES][3], vel[CLOTH_VERTICES][3];
static ClothState state = {.x = x, .velocity = vel};
static ClothReference ref[CLOTH_VERTICES];

cloth_reset(&state, panel, &fabric, ref, NULL, NULL, &shapes);
cloth_step(&state, panel, &fabric, 1.0F / 180.0F, NULL, ref, NULL, NULL, &shapes);
```

`NULL` max distance uses `panel->max_distance`; `NULL` backstop uses `panel->backstop` in `(d, k)` curvature form.

## Inspect a posed garment

Link `garment_cloth_debug` and include `garment/debug.h`:

```c
#include "garment/debug.h"

garment_actor_debug_lines(&actor, rig, pose, layers, selected_joint, draw_line, view);
```

## Verify

From the Studio root, run the feature owner suite:

```powershell
node ai_studio/feature_testing/run.mjs
```

## Bone chains

Link `garment_bone_chain` for particle-only presets, or `garment_bone_chain_surface` for
sampled garment contacts. Each executable links one variant. Their public compile definitions
select the matching state layout in `garment/bone_chain.h`. The compact variant uses four
surface slots and accepts particle-only presets. The surface variant supports 4096 samples.
Both targets are independent of the triangle-cloth library and require only the C runtime.

Link `garment_joint_chain` and include `garment/joint_chain.h` for the two-group joint-only solver. Its state and blend array retain the joint-only ABI. Link one chain target per executable.
