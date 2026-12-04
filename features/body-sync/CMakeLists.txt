cmake_minimum_required(VERSION 3.25)

# The consumer adds net-link, net-bits and coop-net first; Box3D comes through box3d_enable.
include("${CMAKE_CURRENT_LIST_DIR}/../box3d/cmake/Box3D.cmake")

function(body_sync_flags target)
    target_compile_features(${target} PUBLIC c_std_17)
    if(COMMAND nt_set_warning_flags)
        nt_set_warning_flags(${target})
    elseif(NOT MSVC)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    endif()
    if(COMMAND nt_set_sanitizer_flags)
        nt_set_sanitizer_flags(${target})
    endif()
    if(UNIX)
        target_link_libraries(${target} PRIVATE m)
    endif()
endfunction()

# The parts that decide without touching a body: the codec, the sender, the naive receiver,
# authority and the record bytes. No Box3D, so their tests run alone.
add_library(body_sync_parts STATIC src/sync_codec.c src/sync_sender.c src/sync_receiver.c src/sync_playback.c src/sync_policy.c src/sync_authority.c src/sync_table.c src/sync_wire_key.c src/sync_coop_wire.c)
target_include_directories(body_sync_parts PUBLIC include src)
target_link_libraries(body_sync_parts PUBLIC net_bits)
body_sync_flags(body_sync_parts)

# Cue ids: one-shot events played once per endpoint. Pure data: a game that plays cues links it
# beside the seam.
add_library(body_sync_cues STATIC src/sync_cues.c)
target_include_directories(body_sync_cues PUBLIC include)
body_sync_flags(body_sync_cues)

# The seam a game links. The header names b3BodyId, so Box3D's include goes with it.
add_library(body_sync STATIC src/body_sync_real.c src/body_sync_table.c src/body_sync_stats_format.c)
target_include_directories(body_sync PUBLIC include)
box3d_enable(body_sync)
target_link_libraries(body_sync PUBLIC nt::box3d PRIVATE body_sync_parts)
body_sync_flags(body_sync)

# The adapter: one coop-net session driving one seam, so a game writes no glue between them. The
# seam stays transport-free; a game on another session links body_sync alone.
add_library(body_sync_coop STATIC src/body_sync_coop.c)
target_include_directories(body_sync_coop PUBLIC include)
box3d_enable(body_sync_coop)
target_link_libraries(body_sync_coop PUBLIC body_sync coop_net net_link PRIVATE body_sync_parts)
body_sync_flags(body_sync_coop)

# The stand's decisions without physics: scenes as data, the catalog, the scenario parser, the
# schedule, the host rules, metrics and JSON. No Box3D, so its tests run alone.
add_library(body_sync_stand_logic STATIC
    src/stand_scene.c
    src/stand_catalog.c
    src/stand_scenario.c
    src/stand_logic.c
    src/stand_metrics.c
    src/stand_invariants.c)
target_include_directories(body_sync_stand_logic PUBLIC include)
target_link_libraries(body_sync_stand_logic PUBLIC net_link)
body_sync_flags(body_sync_stand_logic)

# The stand: worlds, the test character, the runner over net_link_sim and coop-net, the CLI.
add_library(body_sync_stand STATIC src/stand_world.c src/stand_runner.c src/stand_main.c)
target_link_libraries(body_sync_stand PUBLIC body_sync_stand_logic body_sync body_sync_coop coop_net PRIVATE net_link body_sync_parts body_sync_cues)
box3d_enable(body_sync_stand)
body_sync_flags(body_sync_stand)
add_executable(body_sync_stand_cli cli/main.c)
set_target_properties(body_sync_stand_cli PROPERTIES OUTPUT_NAME body_sync_stand)
target_link_libraries(body_sync_stand_cli PRIVATE body_sync_stand)
body_sync_flags(body_sync_stand_cli)
