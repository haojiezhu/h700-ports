add_library(petari_native_shape_commands STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_j3d_shape.cpp")
target_link_libraries(petari_native_shape_commands PUBLIC galaxy_native_gx_sdk)
target_compile_options(petari_native_shape_commands PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_shape_command_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/j3d_shape_command_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DShapeDraw.cpp")
    target_link_libraries(petari_shape_command_test PRIVATE petari_native_shape_commands starlet::gx petari_native_system petari_scoped_new)
    add_test(NAME petari_shape_commands COMMAND petari_shape_command_test)
endif()
