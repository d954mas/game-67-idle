# The transport-agnostic contract cases, as a library another transport's test links unchanged.
add_library(net_link_contract STATIC net_link_contract.c)
target_include_directories(net_link_contract PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(net_link_contract PUBLIC net_link unity)
nt_set_warning_flags(net_link_contract)
nt_set_sanitizer_flags(net_link_contract)

add_executable(test_net_link_sim test_net_link_sim.c)
target_link_libraries(test_net_link_sim PRIVATE net_link_contract)
nt_set_warning_flags(test_net_link_sim)
nt_set_sanitizer_flags(test_net_link_sim)
add_test(NAME test_net_link_sim COMMAND test_net_link_sim)
add_executable(test_net_link_capture test_net_link_capture.c)
target_link_libraries(test_net_link_capture PRIVATE net_link unity)
# The round-trip case writes records straight through the capture's internal call.
target_include_directories(test_net_link_capture PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src")
nt_set_warning_flags(test_net_link_capture)
nt_set_sanitizer_flags(test_net_link_capture)
add_test(NAME test_net_link_capture COMMAND test_net_link_capture WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(test_net_link_sim test_net_link_capture PROPERTIES LABELS "core")

# The capture file's layout digest, kept as a golden keyed by NET_LINK_CAPTURE_VERSION in goldens/.
get_filename_component(NET_LINK_TEST_GOLDENS_DIR "${CMAKE_CURRENT_LIST_DIR}/../../test-goldens" ABSOLUTE)
add_executable(test_net_link_wire_format test_net_link_wire_format.c "${NET_LINK_TEST_GOLDENS_DIR}/src/test_goldens.c")
target_link_libraries(test_net_link_wire_format PRIVATE net_link unity)
target_include_directories(test_net_link_wire_format PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src" "${NET_LINK_TEST_GOLDENS_DIR}/include")
if(WIN32)
    target_compile_definitions(test_net_link_wire_format PRIVATE _CRT_SECURE_NO_WARNINGS) # the golden bank's getenv and fopen
endif()
nt_set_warning_flags(test_net_link_wire_format)
nt_set_sanitizer_flags(test_net_link_wire_format)
add_test(NAME test_net_link_wire_format COMMAND test_net_link_wire_format WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(test_net_link_wire_format PROPERTIES LABELS "core" ENVIRONMENT "GAME_GOLDENS_DIR=${CMAKE_CURRENT_LIST_DIR}/goldens")
