# Navigation mesh

## Purpose

Optional in-place L1 module for 3D tiled navigation meshes in native and WebAssembly games. One pinned Zlib Recast & Detour subset is shared by consumers. Recast and `DetourNavMeshBuilder` compile only on the host (`nt::navigation_bake`); the runtime target (`nt::navigation`) links only the 6-file Detour query kernel behind a pure C11 API (`-fno-exceptions -fno-rtti`, no STL, no `DetourCrowd`, no `DetourTileCache`). Instances are immutable and single-threaded; per-scene closed gate bitmasks, party AI, formations, line-of-sight and rendering remain game-owned.

## Public surface

Include `cmake/Navigation.cmake`, then call `navigation_enable(target [PUBLIC|PRIVATE])` for runtime targets and `navigation_bake_enable(target [PUBLIC|PRIVATE])` for host-only baking tools.

- `#include "navigation/nav.h"` — pure C11 runtime API:
  - `nav_create` / `nav_destroy` — loads a trusted `.nav` v2 blob into a single `nav_t` (mesh + preallocated query pool, copying tiles into writable memory).
  - `nav_locate`, `nav_sample_height`, `nav_move`, `nav_find_path`, `nav_find_corners`, `nav_raycast` — 3D surface queries, 2D-safe funnel corners, POD corridor splicing, and explicit `nav_result_t` (`NAV_OK`, `NAV_PARTIAL`, `NAV_TRUNCATED`, `NAV_NO_PATH`, `NAV_STALE`).
  - `uint16_t closed_gates` — per-query 15-gate exclusion mask (`NAV_GATE_MASK(id)`) without mutating shared nav data.
  - `nav_debug_polys` — callback traversal of walkable polygons and gate masks.
- `#include "navigation/nav_bake.h"` — host-only C11 baking API (`nav_bake_config_default`, `nav_bake`, `nav_bake_free`): tiled Recast baking (`borderSize = walkableRadius + 3`), unique gate areas (`1..15`), seed-based island pruning, and `.nav` v2 serialization.

## Validation

Run `node --test features/navigation/tests/integration.test.mjs` and `node features/validate_contracts.mjs` from the Studio root. `tests/test_navigation.c` verifies 37-degree tangential wall sliding after contact, unreachable-island pruning, multi-floor bridge and ramp corner filtering, multi-tile seams, adjacent touching vs overlapping gates, strict closed-gate boundaries, corridor invalidation on gate close, node-pool exhaustion, and SHA-256 vendor integrity.

## Compatibility

Feature version `0.1.0` wraps Recast & Detour at the pinned commit in `UPSTREAM.json` (Zlib license) on 32-bit `dtPolyRef` (`NAV2` v2). Built `.nav` artifacts are regenerated with the baker whenever the format changes.

- **PATCH** fixes bugs or build wiring without changing C11 signatures or `.nav` layout.
- **MINOR** adds backwards-compatible C11 operations or bake inputs.
- **MAJOR** changes C11 signatures, gate mask semantics, or `.nav` binary layout.

## Extension points

Games feed triangle meshes, gate footprints and spawn seeds into `nav_bake` (from level JSON, procedural layouts or GLB collision proxies), manage per-scene `closed_gates` masks, and build party following, formations, local avoidance, combat body-blocking and separate line-of-sight geometry on top of `navigation/nav.h`.
