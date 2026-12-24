# Include right after ENGINE_DIR is set, before any add_subdirectory.

# The engine writes its libraries to <game>/build/engine/<NT_PRESET_NAME>. Two trees that share the
# name overwrite each other's libraries, and Ninja links the foreign ones without a word. The
# engine's own default is out of reach of the pack builder, which games add next to the engine.
get_filename_component(NT_PRESET_NAME "${CMAKE_BINARY_DIR}" NAME)

# Configure stops unless the tree is built by the tools the engine pins, however cmake was started;
# a new pin reruns this on the next build. Linux trees are the room servers' and CI's, whose images
# bring their own compiler.
if(CMAKE_HOST_WIN32)
    include("${ENGINE_DIR}/cmake/nt_toolchain_check.cmake")
endif()
