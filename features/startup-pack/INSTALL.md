# Install startup-pack

Add the module after the engine targets exist.

```cmake
add_subdirectory("${GAME_REPO_ROOT}/features/startup-pack" "${CMAKE_BINARY_DIR}/startup-pack")
target_link_libraries(game PRIVATE startup_pack)
```

Include `features/startup_pack.h` and initialize the engine resource and transport subsystems before calling `startup_pack_open`. Show the loading screen while stepping resources. An immediate open error or a terminal `NT_PACK_STATE_FAILED` requires player recovery. On `NT_PACK_STATE_READY` finish any game-owned resource activation and present the first playable frame. Call `startup_pack_after_present` before starting optional downloads. Unmount successful opens at shutdown.
