# Install Navigation

1. Resolve `GAME_REPO_ROOT` using the existing game scaffold, then add:

   ```cmake
   include("${GAME_REPO_ROOT}/features/navigation/cmake/Navigation.cmake")
   navigation_enable(range_scene PUBLIC)
   ```

   For host-only baking tools (guarded by `if(NOT EMSCRIPTEN)`):

   ```cmake
   navigation_bake_enable(build_nav)
   ```

   Do not call `navigation_bake_enable` on Emscripten targets; Recast never enters WebAssembly builds.

2. Add to the consuming game's `dependencies.json` features array:

   ```json
   {"id":"navigation","source":"features/navigation","version":"0.1.0","compatibility":"immutable Detour runtime + host Recast baker; consumer tests required"}
   ```

3. Include `#include "navigation/nav.h"` in runtime code and `#include "navigation/nav_bake.h"` in host baking tools. Keep `nav_world_t` immutable and shared per baked arena; store per-scene closed gate bitmasks (`uint16_t`) in scene state and pass them via `nav_filter_for_gates(closed_gates)`.

4. Append `features/navigation/THIRD_PARTY_NOTICES.txt` (Zlib notice for Recast & Detour) to the game's distributed `THIRD_PARTY_NOTICES.txt`.

5. Validate with:
   - `node --test features/navigation/tests/integration.test.mjs`
   - `node features/validate_contracts.mjs`
   - `node ai_studio/game_tools/live_games.mjs` (when shared feature changes merge)

To disable/uninstall, remove game calls to `navigation/*.h`, the CMake helper calls, the `dependencies.json` row, and the Zlib notice entry.
