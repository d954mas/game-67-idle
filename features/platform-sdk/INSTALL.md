# platform-sdk Install

CMake references `${GAME_REPO_ROOT}/features/platform-sdk` in place. The blank
template wires the web bootstrap and crash reports. The C facade, ad points, cloud
saves and the debug panel are the game's to add; the feature consumer
(`ai_studio/feature_testing/consumer`) shows all of them.

## Build

From the game directory:

```powershell
node tools/build_web.mjs --preset wasm-release --target <target>
```

Targets, manifests and build folders: `references/publish-targets.md`. The build
uses an Emscripten cache inside the game's `build/emscripten-cache`, so a stale or
locked global cache cannot hang a release link. `EM_CACHE` or
`GAME_EMSCRIPTEN_CACHE_DIR` overrides it.

The CMake web step copies `platform-sdk.js` and the selected adapter as
`platform-sdk-adapter.js`. The release packer checks their hashes, embeds the
minified bundle in `game.js`, and leaves both files out of the ZIP.

## Integrate a custom shell

Use these wiring details only when maintaining a custom shell. The SDK is an
L1 transport feature; game-state owns save synchronization and the game owns
progress comparison and runtime loading:

1. Add module paths near the other in-place modules:

   ```cmake
   set(PLATFORM_SDK_DIR "${GAME_REPO_ROOT}/features/platform-sdk")
   set(PLATFORM_SDK_INC "${PLATFORM_SDK_DIR}/include")
   set(PLATFORM_SDK_SRC "${PLATFORM_SDK_DIR}/src")
   set(PLATFORM_SDK_WEB "${PLATFORM_SDK_DIR}/web")
   ```

2. Compile `features/platform-sdk/src/platform_sdk.c` and include
   `features/platform-sdk/include`. Web/Emscripten builds should also compile
   `features/platform-sdk/src/platform_sdk_web.c`; it installs the selected
   JavaScript backend behind the C facade. Also compile `src/platform_sdk_storage.c`
   and `src/platform_sdk_cloud.c` for the C-owned storage transport and its web
   backend. `platform_sdk_install_web_backend()` installs everything. A smaller
   build installs only the parts it calls (`platform_sdk_web.h`). No
   `_platform_sdk_*` name belongs in `EXPORTED_FUNCTIONS`.
   A client linked with `--closure 1` also calls
   `platform_sdk_closure_externs(<target>)` from `cmake/PlatformSdk.cmake`,
   which hands Closure the names the web bridge shares with the platform
   bundle.

3. Set the target with the CMake cache variable `GAME_PUBLISH_TARGET`. CMake takes
   the adapter from `publish-targets/targets.json`.

4. Import, compile and copy only the selected adapter. A release build must not
   ship URLs of other portal SDKs.

5. Route game code through the wrapper only. Game code must not call platform
   globals directly.

6. Read runtime identity and policy from the C wrapper:

   ```text
   target platform
   platform SDK
   externalLinksAllowed
   adsSupported
   rewardedSupported
   storageSupported
   ```

   Prefer capability checks for UI decisions. Example: show Telegram links only
   when `externalLinksAllowed` is true.

7. Install the platform backend through `platform_sdk_set_backend()` for the
   current runtime. Web builds call `platform_sdk_install_web_backend()` before
   `platform_sdk_init()`; mobile/desktop builds can provide a native backend
   with the same C semantics.

8. Route input/gameplay/ad calls through the C facade. Async callbacks use
   `callback + userdata`; `userdata` is caller-owned context, not a platform
   player/account user.

9. Emit SDK-originated lifecycle/ad-flow events from the C facade through
   `features/game-events`. Do not emit events from the JavaScript backend or
   create a second event bus.

   A game that forwards selected typed events to portal analytics may include
   the internal `features/platform_sdk/platform_sdk_measure.h` sink header from
   one recorder/subscriber. Do not call it from gameplay verbs or UI code.

10. For web builds, keep the loading screen as template-owned HTML over the
    canvas. Staged builds import `platform-sdk.js` before appending `game.js`;
    release packaging may embed the selected modules at the start of `game.js`.
    Expose only the internal progress/hide hooks used by `platform_sdk_web.c`,
    and let the C lifecycle hide only after the first playable frame.

11. Compile the portal layer from `${PLATFORM_SDK_SRC}`: `platform_lifecycle.c`,
    `platform_hooks.c`, `platform_sdk_mock.c`, and `platform_sdk_debug.c` when
    the game draws with `features/ui-kit`; add `platform_sdk_devapi.c` and
    `platform_hooks_devapi.c` to DevAPI builds. Call `platform_lifecycle_init`
    and `platform_hooks_init(&(platform_hooks_config_t){...})` once the runtime
    starts, `platform_hooks_update` then `platform_lifecycle_update` each tick,
    and `platform_lifecycle_after_frame_present` after present. Pass
    `GAME_PLATFORM_SDK_DEBUG_UI=1` only in non-release builds; release builds
    must keep that define off.

## Web crash reports

Include `cmake/PlatformSdk.cmake` and call `platform_sdk_crash(target)` before
configuring the HTML. It links `nt_crash`, derives `GAME_CRASH_STORAGE_KEY` from
`game.json` (or `template.json`) and reads the reporter into
`PLATFORM_SDK_DIAGNOSTICS_JS`; a Release build reads the minified copy. Set
`GAME_CRASH_STORAGE_PREFIX` before the call only to keep an existing storage
namespace. The same prefix must reach the C definition and the HTML.

Call `nt_crash_init(GAME_CRASH_STORAGE_KEY, GAME_RUNTIME_BUILD_FINGERPRINT)` once,
after engine initialization and before window and graphics. Set non-secret context
with `nt_crash_set_context()` when the state changes.

Embed the source in the `platform-diagnostics` script block, after the frozen
platform config and before the SDK and the runtime load. Install it with the
runtime URL and the prefix. The shell reports its own loader failures through
`report(kind, error)`, and `intentionalLoss()` hides a deliberate WebGL loss. The
shell keeps the fatal overlay and its `Module.onAbort` handler. It catches loader
I/O failures separately from the runtime's success callback. A failed local SDK
module is fatal; a blocked portal SDK keeps the adapter's fallback.

Do not copy the reporter into a game: the packager compares the inline source and
its arguments with this module. A game with its own prefix, or a runtime file other
than `game.js`, passes the same `crashStoragePrefix` and `runtimeScript` to
`validateWebArtifact`, `packageWebArtifact` and `verifyWebPackage`.

## Verify

The module's own checks are in `README.md`. The C facade tests run in the
consumer's build:

```powershell
cmake --build <build-dir> --target test_platform_sdk test_platform_sdk_events
ctest --test-dir <build-dir> -R platform_sdk --output-on-failure
node features/platform-sdk/scripts/artifact_tools.mjs inspect --target <target> --artifact <game>/build/wasm-release-<target>/bin
```

Before a portal submission: one run with the real SDK, the portal's inspector or
debug panel, and a review of the metadata the account owns.
