cmake_minimum_required(VERSION 3.25)

# The consumer adds net-link and net-bits first; this target only names them.
add_library(coop_net STATIC
    src/coop_session.c
    src/coop_session_host.c
    src/coop_session_guest.c
    src/coop_pending.c
    src/coop_hold.c
    src/coop_wire.c
    src/coop_acks.c
    src/coop_clock.c
    src/coop_stats_format.c
    src/coop_capture_report.c)
target_include_directories(coop_net PUBLIC include)
target_compile_features(coop_net PUBLIC c_std_11)
target_link_libraries(coop_net PUBLIC net_link PRIVATE net_bits)
if(UNIX)
    target_link_libraries(coop_net PRIVATE m)
endif()
if(COMMAND nt_set_warning_flags)
    nt_set_warning_flags(coop_net)
elseif(NOT MSVC)
    target_compile_options(coop_net PRIVATE -Wall -Wextra -Werror)
endif()
if(COMMAND nt_set_sanitizer_flags)
    nt_set_sanitizer_flags(coop_net)
endif()

# Reads a session's net-link capture and prints each endpoint's traffic (coop_capture_report.h).
add_executable(coop_capture_report cli/coop_capture_report.c)
target_link_libraries(coop_capture_report PRIVATE coop_net)
if(COMMAND nt_set_warning_flags)
    nt_set_warning_flags(coop_capture_report)
endif()
if(COMMAND nt_set_sanitizer_flags)
    nt_set_sanitizer_flags(coop_capture_report)
endif()
# A window that is not a number in range is refused with the usage text, before any file is read.
add_test(NAME test_coop_capture_report_refuses_a_bad_window COMMAND coop_capture_report missing.nlcp 1s)
set_tests_properties(test_coop_capture_report_refuses_a_bad_window PROPERTIES LABELS "core" PASS_REGULAR_EXPRESSION "window_s must be")
