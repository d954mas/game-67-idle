cmake_minimum_required(VERSION 3.25)

add_library(garment_cloth STATIC src/cloth.c src/contact.c src/surface_transfer.c src/debug.c src/actor.c src/asset.c)
target_include_directories(garment_cloth PUBLIC include)
target_compile_definitions(garment_cloth PUBLIC FEATURE_GARMENT_CLOTH=1)
target_compile_features(garment_cloth PUBLIC c_std_11)
target_link_libraries(garment_cloth PUBLIC nt_skeletal PRIVATE nt_core nt_math nt_hash)
nt_set_warning_flags(garment_cloth)
# The web stack is 64 KiB, so per-vertex arrays live in thread-local scratch. Unoptimized and sanitized Debug frames are larger.
# Strict IEEE-754 with -fno-math-errno/-fno-trapping-math lets sqrtf emit a single native f32.sqrt instead of errno branches.
target_compile_options(garment_cloth PRIVATE $<$<NOT:$<CONFIG:Debug>>:-Wframe-larger-than=2048>
    $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-O3>
    $<$<AND:$<NOT:$<C_COMPILER_ID:MSVC>>,$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>>:-fno-math-errno;-fno-trapping-math>)
nt_set_sanitizer_flags(garment_cloth)

# Pure C11 geometry kernels for Python authoring and verification tools (tools/garment/host.py).
# Built without sanitizers so an unsanitized Python process can load it via ctypes on Linux CI and Windows alike.
if(NOT EMSCRIPTEN)
    add_library(garment_geom SHARED tools/host/garment_geom.c)
    set_target_properties(garment_geom PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_features(garment_geom PRIVATE c_std_11)
    nt_set_warning_flags(garment_geom)
    target_compile_options(garment_geom PRIVATE
        $<$<NOT:$<C_COMPILER_ID:MSVC>>:-O3;-fno-math-errno;-fno-trapping-math>
        $<$<C_COMPILER_ID:MSVC>:/O2>)
    if(NOT WIN32)
        target_link_libraries(garment_geom PRIVATE m)
    endif()
endif()

# Offline runtime host (tools/host/garment_host.c, driven from tools/garment/host.py): steps the shipped solver at -O2.
# Engine static libraries are not PIC or sanitizer-free off Windows, so only Windows builds this shared host.
if(WIN32 AND NOT EMSCRIPTEN)
    add_library(garment_host SHARED tools/host/garment_host.c src/cloth.c src/contact.c
        src/surface_transfer.c src/debug.c src/actor.c src/asset.c)
    target_include_directories(garment_host PRIVATE include)
    target_compile_features(garment_host PRIVATE c_std_11)
    target_link_libraries(garment_host PRIVATE nt_skeletal nt_core nt_math nt_hash)
    nt_set_warning_flags(garment_host)
    target_compile_options(garment_host PRIVATE $<$<NOT:$<CONFIG:Release>>:-O2>)
endif()
