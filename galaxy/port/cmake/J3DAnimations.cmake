add_library(petari_native_j3d_animations STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_j3d_animation.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphLoader/J3DAnmLoader.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphAnimator/J3DAnimation.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JUtility/JUTNameTab.cpp")
target_link_libraries(petari_native_j3d_animations PUBLIC petari_native_j3d_transform petari_native_archive)
target_compile_options(petari_native_j3d_animations PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
if(BUILD_TESTING)
    add_executable(petari_j3d_animation_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/j3d_animation_tests.cpp")
    target_link_libraries(petari_j3d_animation_test PRIVATE petari_native_j3d_animations petari_scoped_new)
    if(APPLE)
        target_link_options(petari_j3d_animation_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_j3d_animation_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_j3d_animation COMMAND petari_j3d_animation_test)
    set_tests_properties(petari_j3d_animation PROPERTIES TIMEOUT 30)
endif()
