# Every source asset is a conservative pack dependency. The builder remains
# the content owner; this list only guarantees that an asset edit invalidates
# game.ntpack instead of shipping stale bytes.
file(GLOB_RECURSE GAME_PACK_SOURCE_ASSETS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.frag"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.glb"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.mp3"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.vert"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/*.wav"
    "${UI_KIT_DIR}/assets/icons/*.png")

# --- asset pack builder (runs at build time -> game.ntpack + asset-id header) ---
if(NOT EMSCRIPTEN)
    # The engine's face is the BASE, not the shipped font: it draws Ń ń Ё ё in a
    # lighter, narrower hand it borrowed from another typeface, and carries no
    # Turkish or Polish letters at all. tools/merge_font_glyphs.py
    # composes those from the base's own outlines. The result is built here rather
    # than committed -- 14 MB the recipe reproduces byte for byte.
    set(GAME_FONT_BASE
        "${GAME_REPO_ROOT}/external/neotolis-engine/assets/fonts/LilitaOne-RussianChineseKo.ttf")
    set(GAME_FONT_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/fonts/GameDisplay.ttf")
    add_custom_command(
        OUTPUT "${GAME_FONT_SOURCE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/fonts"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/merge_font_glyphs.py"
            --base "${GAME_FONT_BASE}" --out "${GAME_FONT_SOURCE}"
        DEPENDS "${GAME_FONT_BASE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/merge_font_glyphs.py"
        COMMENT "Composing the game font from the engine face"
        VERBATIM
    )
    add_custom_target(feature_test_font ALL DEPENDS "${GAME_FONT_SOURCE}")
    # The generated charset header is a SOURCE, not just a dependency of the
    # pack command below: that is what orders the loc codegen ahead of
    # compiling build_packs.c, which includes it.
    add_executable(build_game_packs src/build_packs.c
        "${GAME_SOURCE_GENERATED_DIR}/loc_charset.gen.h")
    target_include_directories(build_game_packs PRIVATE src "${UI_KIT_INC}")
    target_link_libraries(build_game_packs PRIVATE nt_builder nt_log nt_meshwire)
    target_compile_definitions(build_game_packs PRIVATE _CRT_SECURE_NO_WARNINGS
        UI_KIT_ASSETS_DIR="${UI_KIT_DIR}/assets")
    target_compile_options(build_game_packs PRIVATE -U_DLL)
    nt_set_sanitizer_flags(build_game_packs)
    set_target_properties(build_game_packs PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${GAME_OUTPUT_DIR}")

    include("${GAME_REPO_ROOT}/ai_studio/game_tools/cmake/game_packs.cmake")
    game_pack_inputs("${GAME_PACK_DIR}" "${GAME_PACK_DIR}/game.ntpack" GAME_PACK_RECORD_COMMAND GAME_PACK_DEPFILE)
    add_custom_command(
        OUTPUT "${GAME_PACK_DIR}/game.ntpack" "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/game.h"
            "${GAME_PACK_DIR}/music.ntpack" "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/music.h"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GAME_PACK_DIR}"
        COMMAND $<TARGET_FILE:build_game_packs>
            "${GAME_PACK_DIR}" "${GAME_FONT_SOURCE}"
        COMMAND ${GAME_PACK_RECORD_COMMAND}
        DEPFILE "${GAME_PACK_DEPFILE}"
        DEPENDS build_game_packs src/build_packs.c
            "${GAME_FONT_SOURCE}" ${GAME_PACK_SOURCE_ASSETS}
            assets/audio/sfx/ui_click.wav assets/audio/music/demo_jingle.mp3
            # The font atlas is subset to the corpus, so a string edit must
            # invalidate the pack. Without this line a new character regenerates
            # the header, the atlas is NOT repacked, and the glyph ships as a
            # blank box with every gate green.
            "${GAME_SOURCE_GENERATED_DIR}/loc_charset.gen.h"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "Building game asset pack"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${GAME_ASSETS_DIR}/game.ntpack" "${GAME_ASSETS_DIR}/music.ntpack"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GAME_ASSETS_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GAME_PACK_DIR}/game.ntpack" "${GAME_ASSETS_DIR}/game.ntpack"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${GAME_PACK_DIR}/music.ntpack" "${GAME_ASSETS_DIR}/music.ntpack"
        DEPENDS "${GAME_PACK_DIR}/game.ntpack" "${GAME_PACK_DIR}/music.ntpack"
        COMMENT "Copying asset packs -> bin/assets/"
        VERBATIM
    )
    add_custom_target(game_asset_packs DEPENDS "${GAME_ASSETS_DIR}/game.ntpack" "${GAME_ASSETS_DIR}/music.ntpack")
endif()
