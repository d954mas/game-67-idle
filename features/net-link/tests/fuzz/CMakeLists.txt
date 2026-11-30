cmake_minimum_required(VERSION 3.25)

# libFuzzer harness for the capture reader. A project of its own, configured by hand with
# clang on Linux; no consumer adds it, so no other build sees it. README.md, "Fuzzing", runs it.
project(net_link_fuzz LANGUAGES C)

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

add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../.." _net_link)

add_executable(fuzz_capture fuzz_capture.c)
target_include_directories(fuzz_capture PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../../src")
target_link_libraries(fuzz_capture PRIVATE net_link m)
target_link_options(fuzz_capture PRIVATE -fsanitize=fuzzer)
