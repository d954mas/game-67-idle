get_target_property(_steam_platform_dir steam_platform SOURCE_DIR)

add_executable(test_steam_coop_lobby test_steam_coop_lobby.c)
target_link_libraries(test_steam_coop_lobby PRIVATE steam_coop_lobby unity)
target_include_directories(test_steam_coop_lobby PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
nt_set_warning_flags(test_steam_coop_lobby)
nt_set_sanitizer_flags(test_steam_coop_lobby)
steam_platform_deploy(test_steam_coop_lobby)
add_test(NAME test_steam_coop_lobby COMMAND test_steam_coop_lobby)
set_tests_properties(test_steam_coop_lobby PROPERTIES LABELS "core")

if(STEAM_PLATFORM_HAS_SDK)
    # Live runs on the developer's Steam client as Spacewar, on steam-platform's live helpers,
    # each in a folder of its own with steam_appid.txt; exit 77 is a skip.
    function(_steam_coop_lobby_live name)
        add_executable(${name} ${ARGN})
        target_compile_features(${name} PRIVATE cxx_std_17)
        target_link_libraries(${name} PRIVATE steam_coop_lobby steam_platform_steam_api unity)
        target_include_directories(${name} PRIVATE "${_steam_platform_dir}/tests" "${_steam_platform_dir}/src" "${CMAKE_CURRENT_SOURCE_DIR}/../src")
        set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${name}")
        nt_set_warning_flags(${name})
        steam_platform_deploy(${name} APP_ID 480)
    endfunction()

    # Two processes of one account in one lobby; built, never run by CTest (see the README).
    _steam_coop_lobby_live(steam_coop_lobby_probe steam_coop_lobby_probe.cpp)

    # Starts itself again as the second window.
    _steam_coop_lobby_live(steam_coop_lobby_live steam_coop_lobby_live.cpp)
    add_test(NAME steam_coop_lobby_live COMMAND steam_coop_lobby_live)
    set_tests_properties(steam_coop_lobby_live PROPERTIES LABELS "slow" SKIP_RETURN_CODE 77 TIMEOUT 300)
    # Its simulated no-client path, as steam-platform's live runs: a skip, or a failure when the
    # run claims a client. No Steam is touched.
    set(_expect "${_steam_platform_dir}/tests/expect_no_client_exit.cmake")
    add_test(NAME steam_coop_lobby_live_no_client
        COMMAND "${CMAKE_COMMAND}" -E env --unset=STEAM_PLATFORM_REQUIRE_CLIENT
                "${CMAKE_COMMAND}" "-DRUNS=$<TARGET_FILE:steam_coop_lobby_live>" -DEXPECT=77 -P "${_expect}")
    add_test(NAME steam_coop_lobby_live_no_client_required
        COMMAND "${CMAKE_COMMAND}" -E env STEAM_PLATFORM_REQUIRE_CLIENT=1
                "${CMAKE_COMMAND}" "-DRUNS=$<TARGET_FILE:steam_coop_lobby_live>" -DEXPECT=1 -P "${_expect}")
    set_tests_properties(steam_coop_lobby_live_no_client steam_coop_lobby_live_no_client_required PROPERTIES LABELS "slow")
endif()
