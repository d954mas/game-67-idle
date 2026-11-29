set(fixture "${CMAKE_CURRENT_BINARY_DIR}/cloth_fixtures.gen.h")
add_custom_command(OUTPUT "${fixture}"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_cook.py" --emit "${fixture}"
    DEPENDS test_cook.py ../tools/garment/cook.py VERBATIM)
add_executable(test_garment_cloth test_cloth.c "${fixture}")
target_include_directories(test_garment_cloth PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(test_garment_cloth PRIVATE garment_cloth unity)
nt_set_warning_flags(test_garment_cloth)
nt_set_sanitizer_flags(test_garment_cloth)
add_test(NAME test_garment_cloth COMMAND test_garment_cloth)
add_executable(test_garment_render test_render.c)
target_link_libraries(test_garment_render PRIVATE garment_cloth unity)
nt_set_warning_flags(test_garment_render)
nt_set_sanitizer_flags(test_garment_render)
add_test(NAME test_garment_render COMMAND test_garment_render)
add_executable(test_garment_actor test_actor.c)
target_link_libraries(test_garment_actor PRIVATE garment_cloth nt_hash unity)
nt_set_warning_flags(test_garment_actor)
nt_set_sanitizer_flags(test_garment_actor)
add_test(NAME test_garment_actor COMMAND test_garment_actor)
# The Python writer makes the blob and the C initializers the view must reproduce bit for bit.
set(asset_fixture "${CMAKE_CURRENT_BINARY_DIR}/garment_asset_fixture.gen.h")
add_custom_command(OUTPUT "${asset_fixture}" "${CMAKE_CURRENT_BINARY_DIR}/garment_asset_fixture.garment"
        "${CMAKE_CURRENT_BINARY_DIR}/garment_asset_empty.garment"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_asset.py" --emit "${asset_fixture}"
        "${CMAKE_CURRENT_BINARY_DIR}/garment_asset_fixture.garment" "${CMAKE_CURRENT_BINARY_DIR}/garment_asset_empty.garment"
    DEPENDS test_asset.py ../tools/garment_blob.py ../tools/garment/cook.py VERBATIM)
add_executable(test_garment_asset test_asset.c "${asset_fixture}")
target_include_directories(test_garment_asset PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(test_garment_asset PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(test_garment_asset PRIVATE garment_cloth unity)
nt_set_warning_flags(test_garment_asset)
nt_set_sanitizer_flags(test_garment_asset)
add_test(NAME test_garment_asset COMMAND test_garment_asset)
# The view stops on each malformed blob test_asset.py writes beside the fixture (an exit of 0 is an accepted blob).
foreach(case older-version unknown-tag shapes-without-names shape-count key-backstop rest-backstop offset-in-table
        misaligned outfit-marker)
    add_test(NAME test_garment_asset_rejects_${case} COMMAND test_garment_asset --reject ${case})
    set_tests_properties(test_garment_asset_rejects_${case} PROPERTIES WILL_FAIL TRUE)
endforeach()
add_test(NAME test_garment_cook COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_cook.py")
add_test(NAME test_garment_blob COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_asset.py")
add_test(NAME test_garment_authoring COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_authoring.py")
add_test(NAME test_garment_colliders COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_colliders.py")
add_test(NAME test_garment_record_layout COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_record_layout.py")
# The host stepped against the solver directly; the blob comes from the Python side of the same test.
set(host_fixture "${CMAKE_CURRENT_BINARY_DIR}/garment_host_fixture.garment")
add_custom_command(OUTPUT "${host_fixture}"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_host.py" --emit "${host_fixture}"
    DEPENDS test_host.py ../tools/garment_blob.py ../tools/garment/cook.py VERBATIM)
set_source_files_properties("${host_fixture}" PROPERTIES HEADER_FILE_ONLY TRUE)
add_executable(test_garment_host test_host.c ../tools/host/garment_host.c "${host_fixture}")
target_compile_definitions(test_garment_host PRIVATE "GARMENT_HOST_FIXTURE=\"${host_fixture}\"" _CRT_SECURE_NO_WARNINGS)
target_link_libraries(test_garment_host PRIVATE garment_cloth nt_hash unity)
nt_set_warning_flags(test_garment_host)
nt_set_sanitizer_flags(test_garment_host)
add_test(NAME test_garment_host COMMAND test_garment_host)
set(host_tests test_garment_host)
set(py_tests test_garment_cook test_garment_blob test_garment_authoring test_garment_colliders test_garment_record_layout)
if(TARGET garment_host)
    add_test(NAME test_garment_host_py COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_host.py"
        "$<TARGET_FILE:garment_host>")
    list(APPEND host_tests test_garment_host_py)
    list(APPEND py_tests test_garment_host_py)
endif()
if(TARGET garment_geom)
    set_tests_properties(${py_tests} PROPERTIES ENVIRONMENT "GARMENT_GEOM=$<TARGET_FILE:garment_geom>")
endif()
set_tests_properties(test_garment_actor test_garment_asset test_garment_blob test_garment_cloth test_garment_cook
    test_garment_authoring test_garment_colliders test_garment_record_layout test_garment_render ${host_tests} PROPERTIES LABELS "core")
