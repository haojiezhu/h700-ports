add_library(petari_native_j3d_transform STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_j3d_transform.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DTransform.cpp")
target_link_libraries(petari_native_j3d_transform PUBLIC petari_native_math)
target_compile_options(petari_native_j3d_transform PRIVATE -ffp-contract=off)
if(BUILD_TESTING)
    add_executable(petari_native_j3d_transform_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/j3d_transform_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DShapeMtx.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DStruct.cpp")
    target_link_libraries(petari_native_j3d_transform_test PRIVATE petari_native_j3d_transform galaxy_native_gx_sdk petari_native_gd)
    target_compile_options(petari_native_j3d_transform_test PRIVATE -ffp-contract=off -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_j3d_transform_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_j3d_transform_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_j3d_transform COMMAND petari_native_j3d_transform_test)
endif()
