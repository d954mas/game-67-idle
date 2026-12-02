# Garment cloth

## Purpose

Simulate separately authored garment surfaces on an animated character, on the scheme NvCloth and Chaos Cloth use.
Each sim vertex has a skinned reference; the cloth moves around it inside a max-distance sphere and stays outside a
backstop surface behind it, collides with the body's spheres and cones and with the game's convexes, and the reference
is never repaired by the runtime. Each actor owns a `ClothState` in a single flat arena; actors share the immutable
`GarmentSet` viewed directly from the cooked Blob v6 with zero heap allocations. The host supplies the animated pose in
one Y-up coordinate space measured in meters.

## Public surface

| Input or operation | Meaning |
|---|---|
| Render model contract | `_CLOTH_PIECE` (float, integer values) labels the render vertices that follow each piece; 0 or no attribute is not cloth. A piece's seam is its unlabelled side, which is skinned. Skin weights reference the body's joints. Everything else the cloth needs is authored in the outfit's script and built into its sidecar `<outfit>.cloth.glb`. |
| `garment/garment.h`, `garment_blob.encode`, `decode` | Single runtime header (`garment_cloth` target) and Blob v6 (64-byte `GarmentBlobHeader` + 132-byte `GarmentBlobPiece`, zero-alloc `garment_view(bytes, size, &GarmentView)`). Vertices are stored in canonical `[kinematic | free]` order (`inv_area[:kinematic_count] == 0`), stretch edges in `[WARP | WEFT | DIAG]` slices (8-byte `ClothStretchEdge`), interior bend hinges in `[WARP | OTHER]` slices (16-byte `ClothBendHinge` with prebaked `rest_geom`), backstops in curvature form `(d, k)` (`k < 0` off, `k == 0` plane, `k = 1/R` sphere), and rest-frame inverse quaternions in 20-byte `ClothRestBasis`. The writer validates every value the solver trusts; `garment_view` and `decode` verify bounds, alignment, version and invariants. |
| `garment_actor_update`, `garment_actor_clear` | Steps a wearer's `GarmentActor` against a `GarmentSet` view and `nt_skeleton_t`: pose, world, dt, explicit `reset`, world convexes, `render`, `measure`, and `corrective_weight` (one weight in `[0, 1]` per corrective from `garment_set_corrective(set, name)`, summing to at most 1 within `GARMENT_WEIGHT_SUM_TOLERANCE`, `garment_corrective_weights_valid`; `NULL` is all 0). Joints are interpolated by local slerp + FK per substep; body shapes and convexes are precomputed once per substep across all pieces. `garment_actor_piece` and `garment_actor_backstop` inspect per-piece state and effective backstops for tools. |
| `cloth_reset`, `cloth_step`, `cloth_measure` | Direct low-level surface solver taking runtime max distance and backstop arrays (`NULL` uses the mesh's). Reset places cloth on its reference with zero velocity, pushing free vertices out of shapes along `-b` and convexes through their nearest face. Each substep integrates gravity, 3D frame linear/Euler/centrifugal/Coriolis inertia and normal air drag, then solves unilateral tension-field XPBD stretch, Grinspun Discrete Shells bend (`rest_geom`), fused max-distance/tether/rationalized-backstop projection, and discrete round-cone/convex collision with Coulomb friction. |
| `cloth_vertex_quats_eval` | Smooth per-vertex orthonormal transfer (`det(R) == 1`) from rest to posed surface using prebaked `ClothRestBasis` (`q = q_curr * q0_inv`), with minimal normal rotation fallback on degenerate folds. |
| `garment/debug.h` (`garment_cloth_debug`) | Optional debug-only target for weight, max-distance, tether, reference, backstop, shape and skeleton line overlays (`garment_actor_debug_lines`, `cloth_debug_*`). Not linked into release game binaries. |
| `garment/record_layout.h`, `shaders/garment/garment.glsl` | Single-source C11/GLSL layout constants for the 3-texel palette record and packed `_GARMENT` binding, plus the shared vertex shader (`garment_deform`, `garment_normal`). |
| `garment/probe.h`, `cmake/GarmentCloth.cmake` | Standard DevAPI `garment_probe_json` serializer for `GarmentStats`, and the `garment_cook(...)` CMake helper. |
| `garment_geom`, `garment_host` | Standalone C11 geometry accelerator (`tools/host/garment_geom.c`: `MeshBvh*` BVH closest-point, winding-number inside-mesh, triangle area/ray hits) and offline runtime host (`tools/host/garment_host.c`: loads Blob v6 on a skeleton, steps poses/convexes/correctives, evaluates deltas). Built by `node ai_studio/feature_testing/run.mjs`. |
| `tools/garment/` (8 modules) | Minimal offline Python pipeline: `host` (ctypes wrapper for `garment_geom` + `garment_host`, skeleton/FK/slerp/bake), `mesh` (GLB/skin/clip I/O, barycentric binding, C11 `closest`), `body` (closed body winding/backstop/reach via persistent C11 `MeshBvh`), `cook` (sidecar `<outfit>.cloth.glb` read/write, Blob v6 cook, `_GARMENT` stream staging), `colliders` (round-cone body collider fitting), `corrective` (iterative key-pose equilibrium baking with per-vertex sign-flip damping and `LayerRoom`), `outfit` (authoring API `Outfit`/`Piece`, canonical `[kinematic | free]` ordering), `verify` (G1–G11 geometry + 20 Hz runtime clearance gates). |

## Build order

A script authors the sim mesh, the pins, `r` and its weights, and declares rules that derive maps from other maps.
`Outfit.resolve()` resolves them on copies of the pieces in fixed dependency order:

1. `separate`: moves the outer sim mesh out where a layer gap is thinner than both fabrics;
2. backstop `(b, d, R)` of every piece from the closed body mesh;
3. `layer`: shares skinning weights where layers overlap, sets the outer `d` and limits the inner `r`;
4. script `paint` and `smooth` overrides on `d` and `R`;
5. canonical vertex ordering: permutes each piece into `[kinematic | free]` (when building sidecars/blobs);
6. correctives, in declaration order: iterative runtime drape via `garment_host` until p99 drift over a 2.5 s hold is
   within fabric thickness.

## Correctives

A corrective stores rest-space position deltas, body-direction deltas and key backstops `(d, k)`. At weights `w_k` in
`[0, 1]` (`Σ w_k ≤ 1`), configurations blend with rest coefficient `1 - Σ w_k`:

- **Position**: `rest + Σ w_k δ_k`, skinned.
- **Body direction**: exponential map at `b_rest` of `Σ w_k log(b_rest + δb_k)` (writer refuses keys within
  `asin(0.1) ≈ 5.7°` of `-b_rest`). Skinned and normalized with continuous heaviest-bone fallback if bone blends cancel.
- **Backstop**: `d` and curvature `k = 1/R` (`0` for plane) blend linearly; an off configuration (`k < 0`) contributes
  as a plane at the vertex's reach `r`, turning off only when every active configuration is off. Weight 0 uses the mesh's
  own backstop bit for bit.

## Validation

Run the feature owner suite from the Studio root:

```powershell
node ai_studio/feature_testing/run.mjs
```

This builds `garment_cloth`, `garment_cloth_debug`, `garment_geom` and `garment_host`, and runs all C17 runtime tests
(`test_garment_cloth`, `test_garment_actor`, `test_garment_asset`, `test_garment_render`, `test_garment_host`) and
Python pipeline tests (`test_asset`, `test_cook`, `test_authoring`, `test_host`, `test_verify`, `test_geom`).

Contact is discrete, as in NvCloth: a vertex leaves a shape by the nearest exit, and reference constraints decide where
the cloth belongs. Self-contact and inter-garment contact are outside the feature.

## Compatibility

Version `9.1.0` (Blob v6) supports up to 512 proxy vertices and 1536 unique edges per piece, 64 spheres and 64 cones per
outfit, 16 correctives per outfit and convexes of up to 48 planes. A PATCH preserves public inputs and corrects
implementation defects. A MINOR adds compatible input options or metrics. A MAJOR changes coordinate, ownership,
material or data-layout contracts; recook every outfit and rebuild all linked targets on upgrade.

## Extension points

The game owns garment IDs, outfit scripts and their sidecars, fabrics, body files, collider sets, convexes, reset
events and presentation. See the [install guide](INSTALL.md).

## Secondary bone motion

The independent bone-chain targets simulate caller-owned skeleton joints from a named preset.
Bind model-space rest matrices once, call `lin_chains_step` after sampling the skeleton, then apply
`lin_chains_pose` or read joint offsets. Keep the preset alive for the state lifetime. Joints
use row-major 3-by-4 matrices, Y up, and meters. The caller owns rig data, animation ordering,
and reset timing. Binding returns the count of missing or invalid entries.

The joint-only target keeps two blend groups and the smaller state used by body and hair rigs. The extended targets add neighbor constraints and optional surface contacts. All profiles share joint transforms, animated targets, gravity frames and pose output.
