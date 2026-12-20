add_library(petari_native_collision STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_collision.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Map/KCollision.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Map/KCollisionPlus.cpp")
target_link_libraries(petari_native_collision PUBLIC galaxy_assets petari_native_jmap petari_native_game_math)
target_compile_options(petari_native_collision PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
if(BUILD_TESTING)
    add_executable(petari_native_collision_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_collision_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/StringUtil.cpp")
    target_link_libraries(petari_native_collision_test PRIVATE petari_native_collision petari_native_text petari_scoped_new)
    target_compile_options(petari_native_collision_test PRIVATE -ffunction-sections -fdata-sections)
    if(GALAXY_FILESYSTEM_SEPARATE)
        target_link_libraries(petari_native_collision_test PRIVATE stdc++fs)
    endif()
    if(APPLE)
        target_link_options(petari_native_collision_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_collision_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_collision COMMAND petari_native_collision_test)
endif()
