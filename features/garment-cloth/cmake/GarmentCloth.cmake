# Garment cloth CMake integration helpers for game projects.
#
# Usage:
#   include("${GAME_REPO_ROOT}/features/garment-cloth/cmake/GarmentCloth.cmake")
#   garment_cook(
#       SCRIPT tools/wardrobe_cloth/cook_outfits.py
#       OUTPUT_DIR "${GAME_GARMENT_DIR}"
#       REPORT "${GAME_GARMENT_REPORT}"
#       MODELS_HEADER "${GAME_GARMENT_MODELS_HEADER}"
#       CONFIGURE_DEPENDS "${GAME_OUTFITS_CATALOG}" "${GAME_LOOKS_CATALOG}"
#       DEPENDS content/fabrics.json "${GAME_OUTFITS_CATALOG}" "${GAME_LOOKS_CATALOG}" ${GAME_OUTFIT_MODELS}
#       EXTRA_ARGS ${GAME_GARMENT_PREVIEW_ARGS}
#   )

set(GARMENT_CLOTH_FEATURE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "garment-cloth feature directory")
set(GARMENT_CLOTH_SHADER_DIR "${GARMENT_CLOTH_FEATURE_DIR}/shaders" CACHE INTERNAL "garment-cloth shader root")
set(GARMENT_CLOTH_INCLUDE_DIR "${GARMENT_CLOTH_FEATURE_DIR}/include" CACHE INTERNAL "garment-cloth include root")

function(garment_cook)
    cmake_parse_arguments(GC "" "SCRIPT;OUTPUT_DIR;REPORT;MODELS_HEADER;WORKING_DIRECTORY;OUTPUT_FILES_VAR"
        "CONFIGURE_DEPENDS;DEPENDS;EXTRA_ARGS" ${ARGN})
    if(NOT GC_SCRIPT OR NOT GC_OUTPUT_DIR OR NOT GC_REPORT OR NOT GC_MODELS_HEADER)
        message(FATAL_ERROR "garment_cook requires SCRIPT, OUTPUT_DIR, REPORT, and MODELS_HEADER")
    endif()
    if(NOT GC_WORKING_DIRECTORY)
        set(GC_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    if(NOT TARGET garment_cloth)
        add_subdirectory("${GARMENT_CLOTH_FEATURE_DIR}" "${CMAKE_BINARY_DIR}/garment-cloth" EXCLUDE_FROM_ALL)
    endif()
    if(EMSCRIPTEN)
        if(GC_OUTPUT_FILES_VAR)
            set(${GC_OUTPUT_FILES_VAR} "" PARENT_SCOPE)
        endif()
        return()
    endif()
    if(GC_CONFIGURE_DEPENDS)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${GC_CONFIGURE_DEPENDS})
    endif()
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -B "${GC_SCRIPT}" --list-outputs ${GC_EXTRA_ARGS}
        WORKING_DIRECTORY "${GC_WORKING_DIRECTORY}"
        OUTPUT_VARIABLE _gc_files
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
    string(REPLACE "\r" "" _gc_files "${_gc_files}")
    string(REPLACE "\n" ";" _gc_files "${_gc_files}")
    list(TRANSFORM _gc_files PREPEND "${GC_OUTPUT_DIR}/")
    if(GC_OUTPUT_FILES_VAR)
        set(${GC_OUTPUT_FILES_VAR} "${_gc_files}" PARENT_SCOPE)
    endif()
    get_filename_component(_gc_script_abs "${GC_SCRIPT}" ABSOLUTE BASE_DIR "${GC_WORKING_DIRECTORY}")
    add_custom_command(
        OUTPUT "${GC_REPORT}" "${GC_MODELS_HEADER}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GC_OUTPUT_DIR}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_gc_script_abs}"
            --output "${GC_OUTPUT_DIR}" --depfile "${GC_REPORT}.d"
            --report "${GC_REPORT}" --pack-models-header "${GC_MODELS_HEADER}" ${GC_EXTRA_ARGS}
        DEPFILE "${GC_REPORT}.d"
        BYPRODUCTS ${_gc_files}
        DEPENDS "${_gc_script_abs}"
            "${GARMENT_CLOTH_FEATURE_DIR}/tools/garment_blob.py"
            "${GARMENT_CLOTH_FEATURE_DIR}/tools/garment/cook.py"
            ${GC_DEPENDS}
        WORKING_DIRECTORY "${GC_WORKING_DIRECTORY}"
        VERBATIM)
endfunction()
