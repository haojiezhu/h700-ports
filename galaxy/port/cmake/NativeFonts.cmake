add_library(petari_native_fonts STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/brfnt.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_font.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_ResFont.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_ResFontBase.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_Font.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_CharStrmReader.cpp")
target_link_libraries(petari_native_fonts PUBLIC petari_native_archive petari_headers galaxy_native_gx_sdk galaxy_button_prompts)
target_compile_features(petari_native_fonts PUBLIC cxx_std_17)
if(BUILD_TESTING)
    add_executable(petari_native_fonts_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_fonts_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/GameSystemFontHolder.cpp")
    target_link_libraries(petari_native_fonts_test PRIVATE petari_native_fonts petari_scoped_new)
    add_test(NAME petari_native_fonts COMMAND petari_native_fonts_test)
    set_tests_properties(petari_native_fonts PROPERTIES TIMEOUT 60)
endif()
