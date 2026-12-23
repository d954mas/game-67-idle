# Game Events Install

The feature consumer (`ai_studio/feature_testing/consumer`) shows this wiring.

## Install

Add module variables near the other in-place feature packs:

```cmake
set(GAME_EVENTS_DIR "${GAME_REPO_ROOT}/features/game-events")
set(GAME_EVENTS_INC "${GAME_EVENTS_DIR}/include")
set(GAME_EVENTS_SRC "${GAME_EVENTS_DIR}/src")
```

Compile the core event log unconditionally:

```cmake
target_sources(game PRIVATE "${GAME_EVENTS_SRC}/game_events.c")
target_include_directories(game PRIVATE "${GAME_EVENTS_INC}" ...)
target_compile_definitions(game PRIVATE FEATURE_GAME_EVENTS=1)
```

Compile the renderer wherever the log mirror, DevAPI tail, or analytics is enabled:

```cmake
target_sources(game PRIVATE "${GAME_EVENTS_SRC}/game_event_render.c")
```

Compile `game_events_log_mirror.c` only when `GAME_EVENTS_LOG_MIRROR` is enabled,
compile `game_events_devapi.c` only when the engine DevAPI is enabled, and compile
`game_analytics.c` only when local analytics are enabled:

```cmake
if(GAME_EVENTS_LOG_MIRROR)
  target_sources(game PRIVATE "${GAME_EVENTS_SRC}/game_events_log_mirror.c")
endif()
if(GAME_DEVAPI_ENABLED)
  target_sources(game PRIVATE "${GAME_EVENTS_SRC}/game_events_devapi.c")
endif()
if(GAME_ANALYTICS_ENABLED)
  target_sources(game PRIVATE "${GAME_EVENTS_SRC}/game_analytics.c")
endif()
```

The conductor initializes the event spine at boot, before feature
initialization:

```c
game_events_init();
/* register typed event labels and descriptor tables */
```

Per frame, the shell owns phase order:

```c
game_features_update(w, dt);
game_events_react_begin();
do { game_features_react(w); } while (game_events_react_progressed());
game_events_set_phase(GAME_EVENT_PHASE_RECORD);
game_features_record(w);
game_event_frame_reset();
```

Shut down analytics first, then the event spine:

```c
game_analytics_shutdown();
game_events_shutdown();
```

## Descriptor Registration

Each producer owns its descriptors and registers them at the conductor site. For
example:

```c
game_ev_register();
#if GAME_EVENTS_LOG_MIRROR
game_events_log_mirror_register_descs(game_ev_descs, game_ev_desc_count);
#endif
#if NT_DEVAPI_ENABLED
game_events_devapi_register_descs(game_ev_descs, game_ev_desc_count);
#endif
#if FEATURE_GAME_ANALYTICS
game_analytics_register_descs(game_ev_descs, game_ev_desc_count);
#endif
```

`platform-sdk` is a consumer of this L0 feature. It registers
`platform_sdk_ev_descs` from `features/platform_sdk/platform_sdk_events.h`; the
event spine does not include `platform_sdk.h`.
