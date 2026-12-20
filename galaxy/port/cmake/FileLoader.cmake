add_library(petari_native_file_loader STATIC
    "${PETARI_SOURCE_DIR}/src/Game/System/FileLoader.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/FileLoaderThread.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/FileHolder.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/ArchiveHolder.cpp")
target_link_libraries(petari_native_file_loader PUBLIC petari_native_file_ripper petari_native_async_executor petari_headers)
if(BUILD_TESTING)
    add_executable(petari_native_file_loader_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/native_file_loader_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/FileUtil.cpp")
    target_link_libraries(petari_native_file_loader_test PRIVATE petari_native_file_loader petari_scoped_new)
    target_compile_options(petari_native_file_loader_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_file_loader_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_file_loader_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_file_loader COMMAND petari_native_file_loader_test)
    set_tests_properties(petari_native_file_loader PROPERTIES TIMEOUT 60)
endif()
