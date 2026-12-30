# Install startup-pack

Add the module after the engine targets exist.

```cmake
add_subdirectory("${GAME_REPO_ROOT}/features/startup-pack" "${CMAKE_BINARY_DIR}/startup-pack")
target_link_libraries(game PRIVATE startup_pack)
```

Include `features/startup_pack.h`. After `nt_http_init` and `nt_resource_init`, open the pack and keep its handle. Each frame, before the first pass:

```c
nt_http_update();
if (nt_resource_pack_state(pack) == NT_PACK_STATE_READY) {
    /* fill fonts from nt_resource_entry_bytes here */
    nt_resource_assign_all(pack);
    nt_resource_close(pack);
}
nt_resource_step();
```

`NT_PACK_STATE_FAILED` requires player recovery. It can also come later: after a lost WebGL context the engine reads a closed pack again. `nt_resource_shutdown` releases every pack.
