include_guard(GLOBAL)

# Adds voice-chat to `host` and turns on audio-core's feeds and microphone (the local backend's
# MIC source). audio-core has no target of its own:
# pass the target that compiles its sources as the second argument when it is not `host`.
# A game that raises AUDIO_MAX_FEEDS defines it on both targets alike. Native only.
function(voice_chat_attach host)
    if(EMSCRIPTEN)
        message(FATAL_ERROR "voice-chat is native only: audio-core has no web feeds")
    endif()
    set(audio "${host}")
    if(ARGC GREATER 1)
        set(audio "${ARGV1}")
    endif()
    set(dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_sources(${host} PRIVATE "${dir}/src/voice_chat.c" "${dir}/src/voice_backend_local.c")
    target_include_directories(${host} PRIVATE "${dir}/include" "${dir}/../audio-core/include")
    target_compile_definitions(${host} PRIVATE AUDIO_CORE_FEED_ENABLED=1 AUDIO_CORE_MIC_ENABLED=1)
    if(NOT audio STREQUAL host)
        target_compile_definitions(${audio} PRIVATE AUDIO_CORE_FEED_ENABLED=1 AUDIO_CORE_MIC_ENABLED=1)
    endif()
    # The Steam backend when steam-platform found the SDK; otherwise its open answers NULL.
    if(STEAM_PLATFORM_HAS_SDK AND TARGET steam_platform)
        target_sources(${host} PRIVATE "${dir}/src/voice_backend_steam.cpp")
        target_link_libraries(${host} PRIVATE steam_platform steam_platform_steam_api)
    else()
        target_sources(${host} PRIVATE "${dir}/src/voice_backend_steam_stub.c")
    endif()
endfunction()
