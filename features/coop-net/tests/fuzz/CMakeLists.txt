cmake_minimum_required(VERSION 3.25)

# libFuzzer harnesses for the session's parsing of a peer's packets. A project of its own,
# configured by hand with clang on Linux; no consumer adds it, so no other build sees it.
# README.md, "Fuzzing", runs it.
project(coop_net_fuzz LANGUAGES C)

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

foreach(name fuzz_coop_wire fuzz_coop_session)
    add_executable(${name} ${name}.c)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../../src")
    target_link_libraries(${name} PRIVATE coop_net net_bits m)
    target_link_options(${name} PRIVATE -fsanitize=fuzzer)
endforeach()
