add_library(petari_native_game_memory STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_game_memory.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_aralt.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/HeapMemoryWatcher.cpp")
target_link_libraries(petari_native_game_memory PUBLIC petari_native_heap petari_native_archive)
target_compile_options(petari_native_game_memory PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_game_memory_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/game_memory_tests.cpp")
    target_link_libraries(petari_native_game_memory_test PRIVATE petari_native_game_memory)
    if(APPLE)
        target_link_options(petari_native_game_memory_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_game_memory_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_game_memory COMMAND petari_native_game_memory_test)
    set_tests_properties(petari_native_game_memory PROPERTIES TIMEOUT 30)
endif()
