cmake_minimum_required(VERSION 3.25)
project(nt_navigation VERSION 0.1.0 LANGUAGES C CXX)

if(TARGET feature_navigation OR TARGET nt::navigation)
    message(FATAL_ERROR "A navigation target already exists; use navigation_enable for every consumer")
endif()

set(NAV_VENDOR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/recastnavigation")

function(nt_navigation_apply_cxx_flags target is_vendor)
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target} PRIVATE /EHs-c- /GR-)
        if(is_vendor)
            target_compile_options(${target} PRIVATE /W0)
        elseif(NOT COMMAND nt_set_warning_flags)
            target_compile_options(${target} PRIVATE /W4)
        endif()
    else()
        target_compile_options(${target} PRIVATE -fno-exceptions -fno-rtti)
        if(is_vendor)
            target_compile_options(${target} PRIVATE -w)
        elseif(NOT COMMAND nt_set_warning_flags)
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endif()
    if(NOT is_vendor)
        if(COMMAND nt_set_warning_flags)
            nt_set_warning_flags(${target})
        endif()
        if(COMMAND nt_set_sanitizer_flags)
            nt_set_sanitizer_flags(${target})
        endif()
    endif()
    if(COMMAND nt_set_static_crt_cxx)
        nt_set_static_crt_cxx(${target})
    endif()
    if(COMMAND nt_link_cxx_runtime)
        nt_link_cxx_runtime(${target})
    elseif(EMSCRIPTEN)
        target_link_options(${target} INTERFACE "SHELL:-sDEFAULT_TO_CXX")
    elseif(APPLE)
        target_link_libraries(${target} PUBLIC c++)
    elseif(UNIX)
        target_link_libraries(${target} PUBLIC stdc++)
    endif()
    # A consumer that enables only C links through the C driver, which adds neither
    # the C++ runtime nor, on Linux, libm.
    if(MINGW)
        target_link_libraries(${target} PUBLIC stdc++)
    elseif(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
        target_link_libraries(${target} PUBLIC m)
    endif()
endfunction()

# Runtime core: Detour query kernel only (zero Recast, zero DetourCrowd, zero STL).
add_library(feature_navigation_detour STATIC
    "${NAV_VENDOR_DIR}/Detour/Source/DetourAlloc.cpp"
    "${NAV_VENDOR_DIR}/Detour/Source/DetourAssert.cpp"
    "${NAV_VENDOR_DIR}/Detour/Source/DetourCommon.cpp"
    "${NAV_VENDOR_DIR}/Detour/Source/DetourNavMesh.cpp"
    "${NAV_VENDOR_DIR}/Detour/Source/DetourNavMeshQuery.cpp"
    "${NAV_VENDOR_DIR}/Detour/Source/DetourNode.cpp")
target_include_directories(feature_navigation_detour SYSTEM PUBLIC
    "${NAV_VENDOR_DIR}/Detour/Include")
nt_navigation_apply_cxx_flags(feature_navigation_detour TRUE)

add_library(feature_navigation STATIC
    src/nav_detour.cpp)
target_include_directories(feature_navigation PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(feature_navigation PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(feature_navigation PRIVATE feature_navigation_detour)
nt_navigation_apply_cxx_flags(feature_navigation FALSE)
add_library(nt::navigation ALIAS feature_navigation)

# Host-only baker: Recast + DetourNavMeshBuilder (never compiled or linked into WASM).
if(NOT EMSCRIPTEN)
    add_library(feature_navigation_recast STATIC
        "${NAV_VENDOR_DIR}/Detour/Source/DetourNavMeshBuilder.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/Recast.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastAlloc.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastArea.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastAssert.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastContour.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastFilter.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastMesh.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastMeshDetail.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastRasterization.cpp"
        "${NAV_VENDOR_DIR}/Recast/Source/RecastRegion.cpp")
    target_include_directories(feature_navigation_recast SYSTEM PUBLIC
        "${NAV_VENDOR_DIR}/Detour/Include"
        "${NAV_VENDOR_DIR}/Recast/Include")
    nt_navigation_apply_cxx_flags(feature_navigation_recast TRUE)

    add_library(feature_navigation_bake STATIC
        src/nav_bake.cpp)
    target_include_directories(feature_navigation_bake PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_include_directories(feature_navigation_bake PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(feature_navigation_bake PRIVATE
        feature_navigation_detour feature_navigation_recast)
    nt_navigation_apply_cxx_flags(feature_navigation_bake FALSE)
    add_library(nt::navigation_bake ALIAS feature_navigation_bake)
endif()

if(PROJECT_IS_TOP_LEVEL AND NOT EMSCRIPTEN)
    enable_testing()
    add_executable(test_navigation tests/test_navigation.c)
    set_target_properties(test_navigation PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
    target_link_libraries(test_navigation PRIVATE nt::navigation nt::navigation_bake)
    add_test(NAME navigation_core COMMAND test_navigation)
    set_tests_properties(navigation_core PROPERTIES LABELS "core")
endif()
