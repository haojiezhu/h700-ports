add_library(petari_native_sound_animations STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_sound_animation.cpp")
target_link_libraries(petari_native_sound_animations PUBLIC petari_native_archive)
if(BUILD_TESTING)
    add_executable(petari_sound_animation_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/sound_animation_tests.cpp")
    target_link_libraries(petari_sound_animation_test PRIVATE petari_native_sound_animations petari_scoped_new)
    if(GALAXY_FILESYSTEM_SEPARATE)
        target_link_libraries(petari_sound_animation_test PRIVATE stdc++fs)
    endif()
    add_test(NAME petari_sound_animation COMMAND petari_sound_animation_test)
    set_tests_properties(petari_sound_animation PROPERTIES TIMEOUT 30)
endif()
