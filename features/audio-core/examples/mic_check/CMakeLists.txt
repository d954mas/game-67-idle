cmake_minimum_required(VERSION 3.25)
project(audio_core_mic_check LANGUAGES C)

# A hand-run check of mic.h against the real default input device. It opens the microphone,
# so no test lane builds or runs it.

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

get_filename_component(AUDIO_CORE_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

add_executable(mic_check
    mic_check.c
    "${AUDIO_CORE_DIR}/src/audio_backend_miniaudio.c"
    "${AUDIO_CORE_DIR}/src/audio_miniaudio_impl.c")
target_include_directories(mic_check PRIVATE
    "${AUDIO_CORE_DIR}/include"
    "${AUDIO_CORE_DIR}/src"
    "${AUDIO_CORE_DIR}/vendor/miniaudio")
target_compile_definitions(mic_check PRIVATE AUDIO_CORE_MIC_ENABLED=1 _CRT_SECURE_NO_WARNINGS)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mic_check PRIVATE -Wall -Wextra -Werror -O2)
    # The tests build only the injected device, so this is where the real device path meets the
    # Studio warning set.
    set_source_files_properties("${AUDIO_CORE_DIR}/src/audio_backend_miniaudio.c" PROPERTIES COMPILE_OPTIONS
        "-Wpedantic;-Wshadow;-Wconversion;-Wdouble-promotion;-Wformat=2;-Wundef;-Wno-unused-parameter")
endif()

find_package(Threads REQUIRED)
target_link_libraries(mic_check PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX AND NOT APPLE)
    target_link_libraries(mic_check PRIVATE m)
endif()
