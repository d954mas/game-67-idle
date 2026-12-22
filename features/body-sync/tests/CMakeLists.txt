set(BODY_SYNC_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
set(BODY_SYNC_SCENARIOS "${BODY_SYNC_DIR}/scenarios")

function(body_sync_test name)
    cmake_parse_arguments(T "" "" "LIBS" ${ARGN})
    add_executable(${name} ${name}.c)
    # Internal headers: the tests reach the wire codec, the logic and the world directly.
    target_include_directories(${name} PRIVATE "${BODY_SYNC_DIR}/src")
    target_compile_definitions(${name} PRIVATE BODY_SYNC_SCENARIOS_DIR="${BODY_SYNC_SCENARIOS}")
    target_link_libraries(${name} PRIVATE ${T_LIBS} unity)
    nt_set_warning_flags(${name})
    nt_set_sanitizer_flags(${name})
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()

body_sync_test(test_body_sync_logic LIBS body_sync_stand_logic)
body_sync_test(test_body_sync_cues LIBS body_sync_cues)
body_sync_test(test_body_sync_seam LIBS body_sync net_bits)
body_sync_test(test_body_sync_codec LIBS body_sync_parts)
body_sync_test(test_body_sync_sender LIBS body_sync_parts)
body_sync_test(test_body_sync_authority LIBS body_sync_parts)
body_sync_test(test_body_sync_table LIBS body_sync_parts)
# The byte layouts' digests, kept as goldens keyed by each format's version in goldens/.
get_filename_component(BODY_SYNC_TEST_GOLDENS_DIR "${BODY_SYNC_DIR}/../test-goldens" ABSOLUTE)
body_sync_test(test_body_sync_wire_format LIBS body_sync_parts)
target_sources(test_body_sync_wire_format PRIVATE "${BODY_SYNC_TEST_GOLDENS_DIR}/src/test_goldens.c")
target_include_directories(test_body_sync_wire_format PRIVATE "${BODY_SYNC_TEST_GOLDENS_DIR}/include")
if(WIN32)
    target_compile_definitions(test_body_sync_wire_format PRIVATE _CRT_SECURE_NO_WARNINGS) # the golden bank's getenv and fopen
endif()
set_tests_properties(test_body_sync_wire_format PROPERTIES ENVIRONMENT "GAME_GOLDENS_DIR=${CMAKE_CURRENT_LIST_DIR}/goldens")
if(UNIX)
    target_link_libraries(test_body_sync_table PRIVATE m)
endif()
body_sync_test(test_body_sync_playback LIBS body_sync_parts)
# The config key in coop's build_key, refused at a real handshake on coop-net's test world.
body_sync_test(test_body_sync_config_key LIBS body_sync body_sync_parts coop_net net_link)
target_sources(test_body_sync_config_key PRIVATE "${BODY_SYNC_DIR}/../coop-net/tests/coop_test_world.c")
target_include_directories(test_body_sync_config_key PRIVATE "${BODY_SYNC_DIR}/../coop-net/tests")
# The adapter end to end on the network simulator.
body_sync_test(test_body_sync_coop LIBS body_sync_coop body_sync body_sync_parts coop_net net_link)
box3d_enable(test_body_sync_coop)
body_sync_test(test_body_sync_policy LIBS body_sync_parts)
body_sync_test(test_body_sync_real LIBS body_sync net_bits)
body_sync_test(test_body_sync_stand LIBS body_sync_stand body_sync)
body_sync_test(test_body_sync_free_step LIBS body_sync_stand body_sync)
body_sync_test(test_body_sync_claims LIBS body_sync_stand body_sync)
box3d_enable(test_body_sync_claims)
# Honest throws under loss and jitter, over seeds: expensive, so its own slow cases, one per round trip and walk.
set(loss_sweeps)
foreach(rtt 100 150 200)
    foreach(walk 0 1)
        add_test(NAME test_body_sync_claims_loss_sweep_${rtt}_${walk} COMMAND test_body_sync_claims --sweep ${rtt} ${walk} WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        list(APPEND loss_sweeps test_body_sync_claims_loss_sweep_${rtt}_${walk})
    endforeach()
endforeach()
box3d_enable(test_body_sync_stand)
box3d_enable(test_body_sync_free_step)
# Every shipped scenario is a named case of the command line, on two network columns: as the
# scenario sets its paths, and rough (every guest path at least 150 ms, 10 % loss, reordering),
# where only the invariants are judged. Every run asserts the invariants (README "Invariants").
set(BODY_SYNC_CORE_SCENARIOS two_walk)
set(BODY_SYNC_SLOW_SCENARIOS stack_punch pile_throw cabinet_carry mannequin_hits grab_dispute breakables_break load_four
    edge_throw_cut edge_stall edge_deaf load_overflow pile_settle_loss10 throw_catch
    bounce_wall cut_short cut_long hitch_guest hitch_host two_ping latency_drop latency_rise
    throw_dummy throw_glass_door throw_walker recall_flight recall_carry remove_owned
    catch_guest_throw_100 catch_guest_throw_250 catch_guest_throw_250_resend catch_race catch_miss return_rest cues_relay cues_refused
    sleep_hit_take record_large seat_join_late seat_rejoin seat_host_leave edge_minimize_guest edge_minimize_host
    edge_deaf_long_guest edge_deaf_long_host knock_fall_move
    char_push mug_table_100 mug_table_250 mug_table_jitter seat_join_held seat_rejoin_pile
    rate_host_limited stall_short stall_long deaf_stalled flood_guest
    authority_two_guests authority_three_cross authority_leave
    touch_pile touch_race touch_return touch_heavy touch_host_in_pile)
# One seed, two processes, byte-equal metrics: the core case and the playback's edges.
set(BODY_SYNC_TWICE_SCENARIOS two_walk bounce_wall cut_short cut_long hitch_guest hitch_host two_ping)

set(core_tests test_body_sync_logic test_body_sync_table test_body_sync_wire_format test_body_sync_cues test_body_sync_playback test_body_sync_policy
    test_body_sync_config_key test_body_sync_coop
    test_body_sync_seam test_body_sync_codec test_body_sync_sender test_body_sync_authority test_body_sync_real test_body_sync_stand
    test_body_sync_claims)
set(slow_tests test_body_sync_free_step ${loss_sweeps})
foreach(scn IN LISTS BODY_SYNC_CORE_SCENARIOS BODY_SYNC_SLOW_SCENARIOS)
    add_test(NAME test_body_sync_scn_${scn}
        COMMAND body_sync_stand_cli "${BODY_SYNC_SCENARIOS}/${scn}.scn" --out "${CMAKE_CURRENT_BINARY_DIR}/${scn}.json" --quiet)
    add_test(NAME test_body_sync_rough_scn_${scn}
        COMMAND body_sync_stand_cli "${BODY_SYNC_SCENARIOS}/${scn}.scn" --net rough --out "${CMAKE_CURRENT_BINARY_DIR}/rough_${scn}.json" --quiet)
    if(scn IN_LIST BODY_SYNC_CORE_SCENARIOS)
        list(APPEND core_tests test_body_sync_scn_${scn} test_body_sync_rough_scn_${scn})
    else()
        list(APPEND slow_tests test_body_sync_scn_${scn} test_body_sync_rough_scn_${scn})
    endif()
endforeach()
foreach(scn IN LISTS BODY_SYNC_TWICE_SCENARIOS)
    set(twice test_body_sync_two_processes_${scn})
    if(scn STREQUAL "two_walk")
        set(twice test_body_sync_two_processes)
    endif()
    add_test(NAME ${twice}
        COMMAND "${CMAKE_COMMAND}" -DCLI=$<TARGET_FILE:body_sync_stand_cli> -DSCENARIO=${BODY_SYNC_SCENARIOS}/${scn}.scn
                -DOUT=${CMAKE_CURRENT_BINARY_DIR} -DTAG= -P "${CMAKE_CURRENT_LIST_DIR}/run_twice.cmake")
    if(scn STREQUAL "two_walk")
        list(APPEND core_tests ${twice})
    else()
        list(APPEND slow_tests ${twice})
    endif()
endforeach()
set_tests_properties(${core_tests} PROPERTIES LABELS "core")
set_tests_properties(${slow_tests} PROPERTIES LABELS "slow")
