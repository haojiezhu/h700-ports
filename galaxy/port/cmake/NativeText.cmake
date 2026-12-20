add_library(petari_native_text STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_text.cpp")
target_link_libraries(petari_native_text PUBLIC petari_headers)
target_compile_features(petari_native_text PUBLIC cxx_std_17)

if(BUILD_TESTING)
    add_executable(petari_native_text_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_text_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_text_c_contract.c")
    target_link_libraries(petari_native_text_test PRIVATE petari_native_text)
    set_property(TARGET petari_native_text_test PROPERTY C_STANDARD 11)
    add_test(NAME petari_native_text COMMAND petari_native_text_test)

    add_executable(petari_native_text_petari_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_text_petari_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Map/FileSelectFunc.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Map/FileSelectIconID.cpp"
        "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_CharStrmReader.cpp")
    target_link_libraries(petari_native_text_petari_test PRIVATE petari_native_text)
    add_test(NAME petari_native_text_petari COMMAND petari_native_text_petari_test)
    set_tests_properties(petari_native_text petari_native_text_petari PROPERTIES TIMEOUT 30)
endif()
