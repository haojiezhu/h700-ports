add_library(petari_native_embedded STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/embedded_assets.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/StoryProgressTable.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/PowerStarNumTable.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/ErrorMessageArchive.cpp")
target_link_libraries(petari_native_embedded PUBLIC petari_headers galaxy_assets)
if(BUILD_TESTING)
    add_executable(petari_native_embedded_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_embedded_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/GalaxyNameSortTable.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/GameDataConst.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/ArchiveHolder.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/StringUtil.cpp")
    target_link_libraries(petari_native_embedded_test PRIVATE petari_native_embedded petari_native_jmap petari_native_text petari_scoped_new)
    target_compile_options(petari_native_embedded_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_embedded_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_embedded_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_embedded COMMAND petari_native_embedded_test)
    set_tests_properties(petari_native_embedded PROPERTIES TIMEOUT 30)
endif()
