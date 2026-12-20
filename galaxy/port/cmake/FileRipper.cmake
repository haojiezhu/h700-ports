# The original src/Game/System/FileRipper.cpp is replaced, not linked.
add_library(petari_native_file_ripper STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_file_ripper.cpp")
target_link_libraries(petari_native_file_ripper PUBLIC petari_native_archive petari_headers)
if(BUILD_TESTING)
    add_executable(petari_native_file_ripper_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/game/native_file_ripper_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/FileUtil.cpp")
    target_link_libraries(petari_native_file_ripper_test PRIVATE petari_native_file_ripper petari_scoped_new)
    target_compile_options(petari_native_file_ripper_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_file_ripper_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_file_ripper_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_file_ripper COMMAND petari_native_file_ripper_test)
    set_tests_properties(petari_native_file_ripper PROPERTIES TIMEOUT 60)
endif()
