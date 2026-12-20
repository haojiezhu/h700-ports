add_library(petari_native_jmap STATIC
    "${PETARI_SOURCE_DIR}/src/Game/Util/JMapInfo.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Scene/StageDataHolder.cpp")
target_link_libraries(petari_native_jmap PUBLIC petari_native_archive)
if(BUILD_TESTING)
    add_executable(petari_native_jmap_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_jmap_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/StringUtil.cpp")
    target_link_libraries(petari_native_jmap_test PRIVATE petari_native_jmap petari_native_text petari_scoped_new)
    target_compile_options(petari_native_jmap_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_jmap_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_jmap_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_jmap COMMAND petari_native_jmap_test)
    set_tests_properties(petari_native_jmap PROPERTIES TIMEOUT 60)
endif()
