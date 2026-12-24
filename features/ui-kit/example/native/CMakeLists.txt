cmake_minimum_required(VERSION 3.25)
project(ui_lab LANGUAGES C)

# A standalone consumer of the studio UI kit: engine + kit + this example's own
# scenes, nothing from the game template. It exists to try components and
# themes in the real renderer and to be copied from, one screen at a time.

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

get_filename_component(GAME_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(ENGINE_DIR "${GAME_REPO_ROOT}/external/neotolis-engine")
if(NOT EXISTS "${ENGINE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "engine checkout not found at ${ENGINE_DIR}")
endif()
# Native only: the pack comes from the native builder and there is no web shell.
if(EMSCRIPTEN)
    message(FATAL_ERROR "ui_lab is a native example; a web build is not wired")
endif()

include("${GAME_REPO_ROOT}/ai_studio/game_tools/cmake/build_tree.cmake")
include("${GAME_REPO_ROOT}/ai_studio/game_tools/cmake/game_packs.cmake")

# The kit's on_world role outlines its glyphs; the engine builds that path only on request.
set(NT_FONT_EMBOLDEN_ENABLED ON CACHE BOOL "Glyph outline and synthetic weight for the kit's outlined labels." FORCE)

add_subdirectory("${ENGINE_DIR}" "${CMAKE_BINARY_DIR}/_engine")
if(NOT TARGET nt_builder)
    add_subdirectory("${ENGINE_DIR}/tools/builder" "${CMAKE_BINARY_DIR}/_builder")
    # The pack builder is an offline tool; -O2 keeps a Debug tree from encoding
    # for minutes.
    # The encoder calls the full transcoder per block (UASTC unpack for error
    # and RDO), so that library at -O0 alone makes an encode ~4x slower.
    foreach(nt_builder_opt_tgt nt_basisu_encoder nt_basisu_transcoder_full clipper2 nt_clipper2_bridge tinycthread
            nt_builder builder)
        if(TARGET ${nt_builder_opt_tgt})
            target_compile_options(${nt_builder_opt_tgt} PRIVATE $<$<NOT:$<CONFIG:Release>>:-O2>)
        endif()
    endforeach()
endif()

set(UI_KIT_DIR "${GAME_REPO_ROOT}/features/ui-kit")
set(UI_KIT_INC "${UI_KIT_DIR}/include")
set(UI_KIT_SRC "${UI_KIT_DIR}/src")

set(LAB_TARGET ui_lab)
set(LAB_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
set(LAB_PACK_DIR "${CMAKE_BINARY_DIR}/pack")
set(LAB_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
set(LAB_ASSETS_DIR "${LAB_OUTPUT_DIR}/assets")

add_executable(${LAB_TARGET}
    src/main.c
    src/lab_ui_runtime.c
    src/lab_theme.c
    src/lab.c
    src/lab_chrome.c
    src/scenes/scene_hud.c
    src/scenes/scene_upgrade.c
    src/scenes/scene_result.c
    src/scenes/scene_settings.c
    src/scenes/scene_components.c
    src/scenes/scene_themes.c
    src/scenes/scene_looks.c
    src/scenes/scene_ads.c
    "${UI_KIT_SRC}/ui_tokens.c"
    "${UI_KIT_SRC}/ui_theme.c"
    "${UI_KIT_SRC}/ui_metrics.c"
    "${UI_KIT_SRC}/ui_kit.c"
    "${UI_KIT_SRC}/ui_safe_area.c"
    "${UI_KIT_SRC}/ui_reach.c"
    "${UI_KIT_SRC}/ui_shape.c"
    "${UI_KIT_SRC}/ui_shape_pack.c"
    "${UI_KIT_SRC}/ui_world_anchor.c"
    "${UI_KIT_SRC}/ui_world_label.c"
    "${UI_KIT_SRC}/ui_look.c"
    "${UI_KIT_SRC}/ui_ad.c"
    "${UI_KIT_SRC}/ui_hint.c")
target_include_directories(${LAB_TARGET} PRIVATE src "${UI_KIT_INC}" "${LAB_GENERATED_DIR}")
target_compile_definitions(${LAB_TARGET} PRIVATE
    FEATURE_UI_KIT=1
    NT_DEVAPI_ENABLED=0
    NT_INTROSPECT_ENABLED=$<BOOL:${NT_INTROSPECT_ENABLED}>
    NT_INTROSPECT_WRITE_ENABLED=$<BOOL:${NT_INTROSPECT_WRITE_ENABLED}>
    UI_LAB_PACK_PATH="assets/ui_lab.ntpack"
    _CRT_SECURE_NO_WARNINGS)
# The engine's own UI example's native link set, minus the debug renderers.
target_link_libraries(${LAB_TARGET} PRIVATE
    nt_core nt_app nt_input nt_window nt_math nt_log nt_time nt_resource
    nt_material nt_shared nt_atlas nt_sprite_renderer nt_text_renderer nt_font
    nt_ui nt_render nt_hash nt_memory nt_clipboard
    nt_gfx nt_http_stub nt_fs nt_platform nt_basisu_transcoder_stub nt_meshwire_stub)
if(WIN32)
    target_link_libraries(${LAB_TARGET} PRIVATE winmm)
endif()
nt_set_warning_flags(${LAB_TARGET})
nt_set_sanitizer_flags(${LAB_TARGET})
set_target_properties(${LAB_TARGET} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${LAB_OUTPUT_DIR}")

# --- asset pack: kit art for every theme, demo icons, the scene backdrop, the font ---
file(GLOB_RECURSE LAB_PACK_SOURCE_ASSETS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.png")
if(NOT LAB_PACK_SOURCE_ASSETS)
    message(FATAL_ERROR "no kit art; run node tools/lab.mjs art")
endif()

# Inputs src/build_packs.c reads but that CONFIGURE_DEPENDS above cannot see,
# because they sit outside assets/*.png: the five consumer icons, the engine
# font, and the shaders. Listed by hand so a change to any of them
# invalidates the pack instead of leaving it stale.
set(LAB_PACK_ICONS "")
foreach(icon gold xp energy sword potion)
    list(APPEND LAB_PACK_ICONS "${GAME_REPO_ROOT}/ai_studio/feature_testing/consumer/assets/icons/${icon}.png")
endforeach()
set(LAB_PACK_FONT "${ENGINE_DIR}/assets/fonts/LilitaOne-RussianChineseKo.ttf")
set(LAB_PACK_SHADERS
    "${ENGINE_DIR}/assets/shaders/sprite.vert"
    "${ENGINE_DIR}/assets/shaders/sprite.frag"
    "${ENGINE_DIR}/assets/shaders/slug_text.vert"
    "${ENGINE_DIR}/assets/shaders/slug_text.frag"
    "${ENGINE_DIR}/assets/shaders/sprite_radial.vert"
    "${ENGINE_DIR}/assets/shaders/radial.frag"
    "${UI_KIT_DIR}/shaders/ui_uber.vert"
    "${UI_KIT_DIR}/shaders/ui_uber.frag"
    "${ENGINE_DIR}/assets/shaders/common/globals.glsl")

add_executable(build_ui_lab_packs src/build_packs.c)
target_include_directories(build_ui_lab_packs PRIVATE "${UI_KIT_INC}")
target_link_libraries(build_ui_lab_packs PRIVATE nt_builder nt_log nt_meshwire)
target_compile_definitions(build_ui_lab_packs PRIVATE _CRT_SECURE_NO_WARNINGS)
nt_set_static_crt(build_ui_lab_packs)
nt_set_warning_flags(build_ui_lab_packs)
nt_set_sanitizer_flags(build_ui_lab_packs)
set_target_properties(build_ui_lab_packs PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${LAB_OUTPUT_DIR}")

# The builder runs from the engine root so the shader resource ids match the
# ones every other consumer requests; the example's own files are addressed
# absolutely through the third argument.
game_pack_inputs("${LAB_PACK_DIR}" "${LAB_PACK_DIR}/ui_lab.ntpack" LAB_PACK_RECORD_COMMAND LAB_PACK_DEPFILE)
add_custom_command(
    OUTPUT "${LAB_PACK_DIR}/ui_lab.ntpack" "${LAB_GENERATED_DIR}/ui_lab.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${LAB_PACK_DIR}" "${LAB_GENERATED_DIR}"
    COMMAND $<TARGET_FILE:build_ui_lab_packs>
        "${LAB_PACK_DIR}" "${LAB_GENERATED_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMAND ${LAB_PACK_RECORD_COMMAND}
    DEPFILE "${LAB_PACK_DEPFILE}"
    DEPENDS build_ui_lab_packs src/build_packs.c ${LAB_PACK_SOURCE_ASSETS} ${LAB_PACK_ICONS} ${LAB_PACK_FONT} ${LAB_PACK_SHADERS}
    WORKING_DIRECTORY "${ENGINE_DIR}"
    COMMENT "Building ui_lab asset pack"
    VERBATIM)
add_custom_command(
    OUTPUT "${LAB_ASSETS_DIR}/ui_lab.ntpack"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${LAB_ASSETS_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LAB_PACK_DIR}/ui_lab.ntpack" "${LAB_ASSETS_DIR}/ui_lab.ntpack"
    DEPENDS "${LAB_PACK_DIR}/ui_lab.ntpack"
    COMMENT "Copying ui_lab.ntpack -> bin/assets/"
    VERBATIM)
add_custom_target(ui_lab_packs DEPENDS "${LAB_ASSETS_DIR}/ui_lab.ntpack")
add_dependencies(${LAB_TARGET} ui_lab_packs)
