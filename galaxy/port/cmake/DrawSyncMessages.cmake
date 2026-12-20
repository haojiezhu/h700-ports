if(BUILD_TESTING)
    add_executable(petari_draw_sync_messages_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/draw_sync_message_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/DrawSyncManager.cpp")
    target_link_libraries(petari_draw_sync_messages_test PRIVATE petari_native_threads petari_native_clock)
    target_compile_options(petari_draw_sync_messages_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_draw_sync_messages_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_draw_sync_messages_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_draw_sync_messages COMMAND petari_draw_sync_messages_test)
    set_tests_properties(petari_draw_sync_messages PROPERTIES TIMEOUT 15)
endif()
