# game_packs_before_link(<target> PACKS <file>... [HEADERS <file>... HEADER_USERS <source>...])
#
# Building <target> builds its asset packs too, beside the compile instead of ahead of it:
# add_dependencies() would hold every source of the target until the packs are done.
# PACKS are the files the running game opens. HEADERS are what the packer generates, and
# HEADER_USERS the target's sources that include them, directly or not; only those wait.
# The game CLI fails a build whose user is left out (lib/generated_headers.mjs).
function(game_packs_before_link target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "PACKS;HEADERS;HEADER_USERS")
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_PACKS)
        message(FATAL_ERROR "game_packs_before_link(<target> PACKS <file>... [HEADERS <file>... HEADER_USERS <source>...])")
    endif()
    if(arg_HEADER_USERS AND NOT arg_HEADERS)
        message(FATAL_ERROR "game_packs_before_link: HEADER_USERS needs HEADERS")
    endif()
    # Properties of a mistyped source are set without a word.
    foreach(user IN LISTS arg_HEADER_USERS)
        cmake_path(ABSOLUTE_PATH user BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" OUTPUT_VARIABLE user_path)
        if(NOT EXISTS "${user_path}")
            message(FATAL_ERROR "game_packs_before_link: no such source: ${user}")
        endif()
    endforeach()
    # The stamp's content never changes, and Ninja does not relink for an output left as it was,
    # so a changed asset repacks without relinking the game.
    set(stamp_source "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${target}_packs.in")
    set(stamp "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${target}_packs.stamp")
    file(CONFIGURE OUTPUT "${stamp_source}" CONTENT "packs\n")
    add_custom_command(OUTPUT "${stamp}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${stamp_source}" "${stamp}"
        DEPENDS ${arg_PACKS}
        VERBATIM)
    add_custom_target(${target}_packs DEPENDS "${stamp}")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${stamp}")
    if(arg_HEADER_USERS)
        set_property(SOURCE ${arg_HEADER_USERS} APPEND PROPERTY OBJECT_DEPENDS ${arg_HEADERS})
    endif()
endfunction()

# game_pack_inputs(<pack dir> <first output> <command var> <depfile var>)
#
# Ninja repacks when any file the pack builder read changes, engine shaders and their includes
# too, not only those a DEPENDS list remembers. Add COMMAND ${<command var>} after the builder's
# and DEPFILE "${<depfile var>}"; build_packs.c ends with nt_builder_write_record(<pack dir>).
# Files the builder reads with its own code are not in the record and stay in DEPENDS.
function(game_pack_inputs pack_dir output command_var depfile_var)
    string(SHA1 id "${pack_dir}")
    set(depfile "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/packs_${id}.d")
    set(${command_var} "${CMAKE_COMMAND}" "-DRECORD=${pack_dir}/build_record.txt" "-DOUTPUT=${output}" "-DDEPFILE=${depfile}"
        -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/pack_depfile.cmake" PARENT_SCOPE)
    set(${depfile_var} "${depfile}" PARENT_SCOPE)
endfunction()
