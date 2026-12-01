cmake_minimum_required(VERSION 3.25)

# libFuzzer harnesses for every parser of a peer's bytes in body-sync. A project of its own,
# configured by hand with clang on Linux; no consumer adds it, so no other build sees it.
# README.md, "Fuzzing", runs it.
project(body_sync_fuzz LANGUAGES C)

if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang" OR WIN32)
    message(FATAL_ERROR "libFuzzer harnesses need clang on Linux: cmake -DCMAKE_C_COMPILER=clang")
endif()

# The libraries' asserts are checks too: a build type adds -DNDEBUG and would drop them.
if(CMAKE_BUILD_TYPE)
    message(FATAL_ERROR "configure without CMAKE_BUILD_TYPE: a build type defines NDEBUG and drops asserts")
endif()

# Every library under the fuzzer's coverage and the sanitizers; UB aborts like a crash.
set(FUZZ_SANITIZE -fsanitize=address,undefined,float-divide-by-zero -fno-sanitize-recover=all -fno-omit-frame-pointer)
add_compile_options(-g -O1 ${FUZZ_SANITIZE} -fsanitize=fuzzer-no-link)
add_link_options(${FUZZ_SANITIZE})
# The libraries take the Studio's own warnings, as in every other build.
include("${CMAKE_CURRENT_LIST_DIR}/../../../../external/neotolis-engine/cmake/warnings.cmake")

set(FEATURES "${CMAKE_CURRENT_LIST_DIR}/../../..")
add_subdirectory("${FEATURES}/net-bits" _net_bits)
add_subdirectory("${FEATURES}/net-link" _net_link)
add_subdirectory("${FEATURES}/coop-net" _coop_net)
add_subdirectory("${FEATURES}/body-sync" _body_sync)

function(body_sync_fuzz name)
    cmake_parse_arguments(F "" "" "SOURCES;LIBS;DEFINES" ${ARGN})
    add_executable(${name} ${F_SOURCES})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../../src")
    target_link_libraries(${name} PRIVATE ${F_LIBS} m)
    target_compile_definitions(${name} PRIVATE ${F_DEFINES})
    target_link_options(${name} PRIVATE -fsanitize=fuzzer)
endfunction()

body_sync_fuzz(fuzz_sync_packet SOURCES fuzz_sync_packet.c LIBS body_sync_parts)
body_sync_fuzz(fuzz_stub_state SOURCES fuzz_stub_state.c LIBS body_sync_parts)
body_sync_fuzz(fuzz_stub_record SOURCES fuzz_stub_record.c LIBS body_sync_parts)
body_sync_fuzz(fuzz_authority SOURCES fuzz_authority.c LIBS body_sync_parts)
body_sync_fuzz(fuzz_stand_record SOURCES fuzz_stand_record.c LIBS body_sync_stand_logic)
body_sync_fuzz(fuzz_table SOURCES fuzz_table.c LIBS body_sync_parts)
body_sync_fuzz(fuzz_cues SOURCES fuzz_cues.c LIBS body_sync_cues)
body_sync_fuzz(fuzz_seam_real SOURCES fuzz_seam.c LIBS body_sync DEFINES SEAM_NAME="seam_real")
body_sync_fuzz(fuzz_seam_stub SOURCES fuzz_seam.c LIBS body_sync_stub DEFINES SEAM_NAME="seam_stub")
