# coop-net's lobby flow on a Steam lobby: an L2 binding of steam-platform (L0) and coop-net (L1),
# so both, and net-link before steam-platform for its link target, come first.
if(NOT TARGET coop_net OR NOT TARGET steam_net_link)
    message(FATAL_ERROR "steam-coop-lobby: add features/net-link, features/coop-net and features/steam-platform (after net-link) before this feature.")
endif()

add_library(steam_coop_lobby STATIC src/steam_coop_lobby.c)
target_include_directories(steam_coop_lobby PUBLIC include)
target_link_libraries(steam_coop_lobby PUBLIC coop_net steam_net_link steam_platform)
target_compile_features(steam_coop_lobby PUBLIC c_std_11)
if(COMMAND nt_set_warning_flags)
    nt_set_warning_flags(steam_coop_lobby)
elseif(NOT MSVC)
    target_compile_options(steam_coop_lobby PRIVATE -Wall -Wextra -Werror)
endif()
if(COMMAND nt_set_sanitizer_flags)
    nt_set_sanitizer_flags(steam_coop_lobby)
endif()
