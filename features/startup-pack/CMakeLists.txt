add_library(startup_pack STATIC src/startup_pack.c)
target_include_directories(startup_pack PUBLIC include)
target_link_libraries(startup_pack PUBLIC nt_resource)
