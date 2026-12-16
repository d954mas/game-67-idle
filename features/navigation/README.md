# Navigation mesh

## Purpose

Optional in-place L1 module for 3D tiled navigation meshes in native and WebAssembly games. One pinned Zlib Recast & Detour subset is shared by consumers. Recast and `DetourNavMeshBuilder` compile only on the host (`nt::navigation_bake`); the runtime target (`nt::navigation`) links only the Detour query core and `DetourPathCorridor` splice behind a pure C11 API (`-fno-exceptions -fno-rtti`, no STL, no `DetourCrowd`, no `DetourTileCache`). Worlds are immutable at runtime; per-scene gate masks, party coordination, formations, line-of-sight and rendering remain game-owned.

## Public surface

Include `cmake/Navigation.cmake`, then call `navigation_enable(target [PUBLIC|PRIVATE])` for runtime targets and `navigation_bake_enable(target [PUBLIC|PRIVATE])` for host-only baking tools.

- `#include "navigation/nav.h"` — pure C11 runtime API:
  - `nav_world_create` / `nav_world_destroy` — validates container header, payload CRC32 and every `dtMeshHeader`, copies tiles into world-owned memory, and creates an immutable shared world.
  - `nav_query_create` / `nav_query_destroy` — preallocated query context with fixed A* node pool (zero allocations per movement tick).
  - `nav_locate`, `nav_sample_height`, `nav_move_surface`, `nav_find_path`, `nav_find_corners`, `nav_raycast` — 3D surface queries, funnel corners, POD corridor splicing, and explicit status flags (`NAV_OK`, `NAV_PARTIAL`, `NAV_BLOCKED_BY_GATE`, `NAV_NO_PATH`, `NAV_NOT_FOUND`, `NAV_BUFFER_TOO_SMALL`, `NAV_OUT_OF_NODES`, `NAV_STALE`, `NAV_CORRUPT_BLOB`).
  - `nav_filter_for_gates(closed_gates)` — per-query 15-gate exclusion mask without mutating shared worlds.
  - `nav_debug_tile_count`, `nav_debug_tile_poly_count`, `nav_debug_read_poly` — O(1) polygon inspection by `(tile, poly)`.
- `#include "navigation/nav_bake.h"` — host-only C11 baking API (`nav_bake_config_default`, `nav_bake`, `nav_bake_free`): tiled Recast baking with `borderSize = walkableRadius + 3`, unique gate areas (`1..15`), seed-based unreachable-island pruning, and versioned CRC32 `.nav` serialization.

## Validation

Run `node --test features/navigation/tests/integration.test.mjs` and `node features/validate_contracts.mjs` from the Studio root. The standalone C11 suite (`tests/test_navigation.c`) tests 37-degree angled walls, unreachable-island pruning, multi-floor bridges over underpasses, multi-tile seams with adjacent gates, closed-gate escape, cross-world handle rejection, node-pool exhaustion, corner buffer truncation, corrupted tile payload rejection, and overlapping-gate bake failures, plus SHA-256 verification against `UPSTREAM.json`.

## Compatibility

Feature version `0.1.0` wraps Recast & Detour at the pinned commit in `UPSTREAM.json` (Zlib license). The runtime profile compiles C++17 internally with exceptions and RTTI disabled, exposes a C11 ABI (`extern "C"`), and keeps native and WASM builds on the same 32-bit `dtPolyRef` container format (`NAV1` v1).

- **PATCH** fixes bugs, validation checks, or build wiring without changing the C11 API, `.nav` container format, or query semantics.
- **MINOR** adds backwards-compatible C11 operations or bake options while preserving existing `.nav` v1 blobs and API contracts.
- **MAJOR** changes `.nav` binary layout, removes or alters C11 signatures, changes gate flag layout, or upgrades upstream Detour tile ABI.

## Extension points

Games supply triangle meshes, gate volumes and spawn seeds to `nav_bake` (from procedural layouts, JSON descriptors, or GLB collision proxies), choose per-scene `closed_gates` bitmasks, and implement party following, formations, local avoidance, combat body-blocking and separate line-of-sight geometry on top of `navigation/nav.h`.
