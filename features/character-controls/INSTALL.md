# Install character controls

Add the module before defining consumer targets.

```cmake
add_subdirectory("${GAME_REPO_ROOT}/features/character-controls" "${CMAKE_BINARY_DIR}/character-controls")
target_link_libraries(game PRIVATE character_controls)
```

Record the module in the game's `dependencies.json`. Include
`features/character_controls/character_controls.h` in input adapters. Keep a zero-initialized
`character_touch_t` per controlled viewport. Feed touch contacts in logical screen units and
supply separate device gains to the look function.

Run the standalone consumer from the Studio root.

```powershell
cmake -S features/character-controls -B build/character-controls
cmake --build build/character-controls --config Debug
ctest --test-dir build/character-controls -C Debug -L core --output-on-failure
```
