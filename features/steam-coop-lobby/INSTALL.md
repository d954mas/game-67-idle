# Install steam coop lobby

## Link

Add it after net-link, coop-net and steam-platform (net-link before
steam-platform, so `steam_net_link` exists):

```cmake
set(STEAM_COOP_LOBBY_DIR "${GAME_REPO_ROOT}/features/steam-coop-lobby")
add_subdirectory("${STEAM_COOP_LOBBY_DIR}" "${CMAKE_BINARY_DIR}/steam-coop-lobby")
target_link_libraries(game PRIVATE steam_coop_lobby)
```

`steam_coop_lobby` links `coop_net`, `steam_net_link` and `steam_platform`
publicly. Record its source and version from `feature.json` in the game's
`dependencies.json` beside theirs.

## Use

1. After `steam_platform_start` and `steam_lobby_start`, create one binding
   with the session's `build_key`, the lobby size and a P2P `virtual_port`.
   In a development build pass `steam_coop_lobby_parse_dial_local(argc, argv)`
   as `dial_local_port`.
2. Host: `steam_coop_lobby_host`; open the link with
   `steam_coop_lobby_open_host_link` (any time, before or after the lobby) and
   the session on it; `steam_coop_lobby_set_session` with that session, and
   NULL before destroying it.
3. Guest: `steam_coop_lobby_join` with `steam_lobby_launch_lobby(argc, argv)` at
   start, or the lobby of a `JOIN_REQUESTED` event. On `DIAL`,
   `steam_coop_lobby_open_guest_link` and a session on it; report the session's
   WELCOME (`steam_coop_lobby_seated`) and its close (`steam_coop_lobby_closed`,
   then destroy session and link). A session that fails to open is a close:
   destroy the link and report `steam_coop_lobby_closed`.
4. Each frame: `steam_platform_run_frame`, `steam_coop_lobby_update`,
   `steam_coop_lobby_next_event` until false.
5. On `ENDED` a guest destroys its session and link if it has them. On
   `LOBBY_LOST` a host keeps its run and may host again.
6. Teardown: the host link, then the binding, then `steam_platform_stop`.

## Verify

```powershell
cmake --build ai_studio/feature_testing/consumer/build/feature-verify --target test_steam_coop_lobby
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "^test_steam_coop_lobby$" --output-on-failure
cmake -E env STEAM_PLATFORM_REQUIRE_CLIENT=1 ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify-steam -R "steam_coop_lobby" -L "core|slow" --output-on-failure
node features/validate_contracts.mjs
```

## Uninstall

Remove the `add_subdirectory` and the link, and its line in `dependencies.json`.
