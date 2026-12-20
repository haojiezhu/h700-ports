add_library(petari_native_j3d_skinning STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_j3d_skinning.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_j3d_matrices.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphAnimator/J3DMtxBuffer.cpp")
target_link_libraries(petari_native_j3d_skinning PUBLIC petari_native_j3d_transform galaxy_native_gx_sdk)
target_compile_options(petari_native_j3d_skinning PRIVATE -ffp-contract=off -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_j3d_skinning_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/j3d_skinning_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphAnimator/J3DJointTree.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphAnimator/J3DJoint.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphAnimator/J3DModelData.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphAnimator/J3DMaterialAttach.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DSys.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DTevs.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DVertex.cpp")
    target_link_libraries(petari_native_j3d_skinning_test PRIVATE petari_scoped_new petari_native_j3d_skinning petari_native_gd galaxy_native_gx_sdk starlet::gx)
    target_compile_options(petari_native_j3d_skinning_test PRIVATE -ffp-contract=off -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_j3d_skinning_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_j3d_skinning_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_j3d_skinning COMMAND petari_native_j3d_skinning_test)
endif()
