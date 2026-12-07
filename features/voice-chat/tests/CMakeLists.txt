get_filename_component(VOICE_FEATURES_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(VOICE_AUDIO_DIR "${VOICE_FEATURES_DIR}/audio-core")
include("${CMAKE_CURRENT_LIST_DIR}/../voice_chat.cmake")
find_package(Threads REQUIRED)

# audio-core without a device, mixed on the test's thread through lockstep capture, with a feed
# for every slot of the stand's four endpoints.
add_library(voice_chat_test_audio STATIC
    "${VOICE_AUDIO_DIR}/src/audio_backend_miniaudio.c"
    "${VOICE_AUDIO_DIR}/src/audio_miniaudio_impl.c")
target_include_directories(voice_chat_test_audio PUBLIC "${VOICE_AUDIO_DIR}/src" "${VOICE_AUDIO_DIR}/include" PRIVATE "${VOICE_AUDIO_DIR}/vendor")
target_compile_definitions(voice_chat_test_audio PUBLIC
    AUDIO_MINIAUDIO_TEST_NO_DEVICE=1 AUDIO_CORE_CAPTURE_ENABLED=1 AUDIO_MAX_FEEDS=32 PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(voice_chat_test_audio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX AND NOT APPLE)
    target_link_libraries(voice_chat_test_audio PUBLIC m)
endif()

add_executable(test_voice_chat test_voice_chat.c voice_backend_contract.c)
add_executable(test_voice_chat_sim test_voice_chat_sim.c "${VOICE_FEATURES_DIR}/coop-net/tests/coop_test_world.c")
target_include_directories(test_voice_chat_sim PRIVATE "${VOICE_FEATURES_DIR}/coop-net/tests")
target_link_libraries(test_voice_chat_sim PRIVATE coop_net)
foreach(test_name test_voice_chat test_voice_chat_sim)
    voice_chat_attach(${test_name} voice_chat_test_audio)
    target_include_directories(${test_name} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src")
    target_link_libraries(${test_name} PRIVATE voice_chat_test_audio unity)
    nt_set_warning_flags(${test_name})
    nt_set_sanitizer_flags(${test_name})
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
set_tests_properties(test_voice_chat test_voice_chat_sim PROPERTIES LABELS "core")

# The packet layout's digest, kept as a golden keyed by VOICE_WIRE_VERSION in goldens/.
add_executable(test_voice_wire_format test_voice_wire_format.c "${VOICE_FEATURES_DIR}/test-goldens/src/test_goldens.c")
target_include_directories(test_voice_wire_format PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src" "${VOICE_FEATURES_DIR}/test-goldens/include")
target_link_libraries(test_voice_wire_format PRIVATE unity)
if(WIN32)
    target_compile_definitions(test_voice_wire_format PRIVATE _CRT_SECURE_NO_WARNINGS) # the golden bank's getenv and fopen
endif()
nt_set_warning_flags(test_voice_wire_format)
nt_set_sanitizer_flags(test_voice_wire_format)
add_test(NAME test_voice_wire_format COMMAND test_voice_wire_format)
set_tests_properties(test_voice_wire_format PROPERTIES LABELS "core" ENVIRONMENT "GAME_GOLDENS_DIR=${CMAKE_CURRENT_LIST_DIR}/goldens")
