# Loaded by the first project() call of a game's PC tree (CMAKE_PROJECT_TOP_LEVEL_INCLUDES,
# set by lib/native_configure.mjs).
#
# The compiler cache serves the engine and the shared modules only. A miss costs more than
# half a compile on top of it, and the game's own sources change too often to earn that back.

function(game_tools_compile_uncached dir)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if(NOT type MATCHES "^(INTERFACE_LIBRARY|UTILITY)$")
            set_target_properties(${target} PROPERTIES C_COMPILER_LAUNCHER "" CXX_COMPILER_LAUNCHER "")
        endif()
    endforeach()
    get_property(children DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(child IN LISTS children)
        cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${child}" NORMALIZE inside_game)
        if(inside_game)
            game_tools_compile_uncached("${child}")
        endif()
    endforeach()
endfunction()

# Targets exist only once the game's own CMakeLists.txt has run to its end.
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL game_tools_compile_uncached "${CMAKE_SOURCE_DIR}")
