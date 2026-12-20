add_library(petari_native_archive STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_archive.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRArchivePri.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRArchivePub.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRFileLoader.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRFileFinder.cpp")
target_link_libraries(petari_native_archive PUBLIC galaxy_assets petari_native_dvd petari_native_heap petari_headers)
if(BUILD_TESTING)
    add_executable(petari_native_archive_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_archive_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/ArchiveHolder.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/ResourceHolder.cpp")
    target_link_libraries(petari_native_archive_test PRIVATE petari_native_archive petari_scoped_new)
    target_compile_options(petari_native_archive_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_archive_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_archive_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_archive COMMAND petari_native_archive_test)
    set_tests_properties(petari_native_archive PROPERTIES TIMEOUT 60)
endif()
