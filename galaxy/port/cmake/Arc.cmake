add_library(petari_native_arc STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/u8.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_arc.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_arcResourceAccessor.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_resourceAccessor.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_LinkList.cpp")
target_link_libraries(petari_native_arc PUBLIC petari_native_archive petari_headers)
if(BUILD_TESTING)
    add_executable(petari_native_arc_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_arc_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_arc_c_contract.c")
    target_link_libraries(petari_native_arc_test PRIVATE petari_native_arc petari_scoped_new)
    add_test(NAME petari_native_arc COMMAND petari_native_arc_test)
    set_tests_properties(petari_native_arc PROPERTIES TIMEOUT 60)
endif()
