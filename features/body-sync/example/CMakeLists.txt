# The stand in an engine window ("guest's view"), on debug shapes. Optional: it needs the
# engine's window, graphics and shape renderer, so it is never part of the default build or of
# CTest. The run, camera and recording (stand_view.c) are kept apart from the drawing
# (stand_view_draw.c), so a game's target links body_sync_view and passes its own drawer.
if(NOT TARGET nt_window OR NOT TARGET nt_gfx OR NOT TARGET nt_shape_renderer OR NOT TARGET nt_app OR NOT TARGET nt_text_renderer
   OR NOT TARGET nt_builder)
    message(STATUS "body-sync: the stand viewer needs the engine's window, renderers and pack builder; skipped")
    return()
endif()

# The debug drawer's text: DejaVu Sans Mono and the text shaders from the engine's assets, packed
# at build time; the pack's generated header names their resource ids.
get_target_property(BODY_SYNC_ENGINE_DIR nt_core SOURCE_DIR)
get_filename_component(BODY_SYNC_ENGINE_DIR "${BODY_SYNC_ENGINE_DIR}/../.." ABSOLUTE)
set(BODY_SYNC_VIEW_TEXT_DIR "${CMAKE_CURRENT_BINARY_DIR}/text")
set(BODY_SYNC_VIEW_TEXT_PACK "${BODY_SYNC_VIEW_TEXT_DIR}/body_sync_view_text.ntpack")
add_executable(body_sync_view_pack EXCLUDE_FROM_ALL stand_view_pack.c)
target_link_libraries(body_sync_view_pack PRIVATE nt_builder nt_log nt_meshwire)
target_compile_definitions(body_sync_view_pack PRIVATE _CRT_SECURE_NO_WARNINGS)
add_custom_command(
    OUTPUT "${BODY_SYNC_VIEW_TEXT_PACK}" "${BODY_SYNC_VIEW_TEXT_DIR}/body_sync_view_text.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${BODY_SYNC_VIEW_TEXT_DIR}"
    COMMAND $<TARGET_FILE:body_sync_view_pack> "${BODY_SYNC_VIEW_TEXT_PACK}" "${BODY_SYNC_VIEW_TEXT_DIR}"
    DEPENDS body_sync_view_pack stand_view_pack.c "${BODY_SYNC_ENGINE_DIR}/assets/fonts/DejaVuSansMono.ttf"
        "${BODY_SYNC_ENGINE_DIR}/assets/shaders/slug_text.vert" "${BODY_SYNC_ENGINE_DIR}/assets/shaders/slug_text.frag"
        "${BODY_SYNC_ENGINE_DIR}/assets/shaders/sprite.vert" "${BODY_SYNC_ENGINE_DIR}/assets/shaders/sprite.frag"
    WORKING_DIRECTORY "${BODY_SYNC_ENGINE_DIR}"
    COMMENT "Packing the stand viewer's text"
    VERBATIM)
add_custom_target(body_sync_view_text DEPENDS "${BODY_SYNC_VIEW_TEXT_PACK}")

add_library(body_sync_view STATIC EXCLUDE_FROM_ALL stand_view.c stand_view_draw.c stand_view_text.c)
add_dependencies(body_sync_view body_sync_view_text)
target_include_directories(body_sync_view PUBLIC "${CMAKE_CURRENT_LIST_DIR}" PRIVATE "${BODY_SYNC_VIEW_TEXT_DIR}")
target_compile_definitions(body_sync_view PRIVATE BODY_SYNC_VIEW_TEXT_PACK="${BODY_SYNC_VIEW_TEXT_PACK}")
# nt_gfx is public: a drawer's configure_gfx edits its description. The engine's codec stubs
# are the program's choice, not the library's: a game links its real transcoder and mesh codec.
target_link_libraries(body_sync_view PUBLIC body_sync_stand nt_gfx
    PRIVATE nt_core nt_app nt_time nt_input nt_window nt_shape_renderer nt_math nt_log
            nt_text_renderer nt_sprite_renderer nt_atlas nt_font nt_material nt_resource nt_fs nt_hash nt_render nt_shared)
# Recording and screenshots need the engine's recorder, which only some platforms build.
if(TARGET nt_recorder AND TARGET nt_fpng)
    target_link_libraries(body_sync_view PRIVATE nt_recorder nt_fpng)
    target_compile_definitions(body_sync_view PRIVATE BODY_SYNC_VIEW_RECORDER=1)
else()
    message(STATUS "body-sync: no engine recorder on this platform; the viewer cannot record")
endif()
nt_set_warning_flags(body_sync_view)

add_executable(body_sync_stand_view EXCLUDE_FROM_ALL main.c)
target_link_libraries(body_sync_stand_view PRIVATE body_sync_view nt_basisu_transcoder_stub nt_meshwire_stub nt_http_stub)
nt_set_warning_flags(body_sync_stand_view)
