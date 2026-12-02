foreach(test_name test_coop_wire test_coop_session test_coop_traffic test_coop_hostile test_coop_stats test_coop_resilience test_coop_pace test_coop_slots)
    add_executable(${test_name} ${test_name}.c coop_test_world.c)
    # The wire parser is internal; its tests feed it bytes directly and craft illegal ones with net-bits.
    target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src")
    target_link_libraries(${test_name} PRIVATE coop_net net_bits unity)
    nt_set_warning_flags(${test_name})
    nt_set_sanitizer_flags(${test_name})
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
set_tests_properties(test_coop_wire test_coop_session test_coop_traffic test_coop_hostile test_coop_stats test_coop_resilience test_coop_pace test_coop_slots PROPERTIES LABELS "core")

# The report's command line refuses a window that is not a number in range: exit 2 and the
# usage text, before any file is read.
add_test(NAME test_coop_capture_report_refuses_a_bad_window
    COMMAND "${CMAKE_COMMAND}" -DEXE=$<TARGET_FILE:coop_capture_report> "-DARGS=missing.nlcp;1s" -DRC=2 "-DEXPECT=window_s must be"
            -P "${CMAKE_CURRENT_LIST_DIR}/expect_exit.cmake")
set_tests_properties(test_coop_capture_report_refuses_a_bad_window PROPERTIES LABELS "core")
