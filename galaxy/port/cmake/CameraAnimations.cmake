add_library(petari_native_camera_animations STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_camera_animation.cpp")
target_link_libraries(petari_native_camera_animations PUBLIC petari_native_archive)
if(BUILD_TESTING)
    add_executable(petari_native_camera_animation_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/camera_animation_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Camera/CameraAnim.cpp")
    target_link_libraries(petari_native_camera_animation_test PRIVATE petari_native_camera_animations petari_native_game_math petari_scoped_new)
    target_compile_options(petari_native_camera_animation_test PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
    if(GALAXY_FILESYSTEM_SEPARATE)
        target_link_libraries(petari_native_camera_animation_test PRIVATE stdc++fs)
    endif()
    if(APPLE)
        target_link_options(petari_native_camera_animation_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_camera_animation_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_camera_animations COMMAND petari_native_camera_animation_test)
endif()
