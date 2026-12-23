# Install Navigation

1. Resolve `GAME_REPO_ROOT`, then add:

   ```cmake
   include("${GAME_REPO_ROOT}/features/navigation/cmake/Navigation.cmake")
   navigation_enable(range_scene PUBLIC)
   ```

   For host-only baking targets (guarded by `if(NOT EMSCRIPTEN)`):

   ```cmake
   navigation_bake_enable(build_game_packs)
   ```

2. Record the module and the version from its `feature.json` in the game's `dependencies.json`.

3. Include `#include "navigation/nav.h"` in runtime code and `#include "navigation/nav_bake.h"` in host baking tools. Pass per-scene `uint16_t closed_gates` (`NAV_GATE_MASK(id)`) directly to queries.

4. Validate with `node --test features/navigation/tests/integration.test.mjs`.
