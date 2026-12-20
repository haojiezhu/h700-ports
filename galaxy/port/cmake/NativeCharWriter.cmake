add_library(petari_native_charwriter STATIC
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_CharWriter.cpp")
target_link_libraries(petari_native_charwriter PUBLIC galaxy_native_gx_sdk petari_native_fonts)

if(BUILD_TESTING)
    add_library(galaxy_native_charwriter_fixture INTERFACE)
    target_include_directories(galaxy_native_charwriter_fixture INTERFACE
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics")
    target_link_libraries(galaxy_native_charwriter_fixture INTERFACE petari_native_charwriter)
    add_executable(galaxy_native_charwriter_tests
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_charwriter_tests.cpp")
    target_include_directories(galaxy_native_charwriter_tests PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi")
    target_link_libraries(galaxy_native_charwriter_tests PRIVATE
        galaxy_native_charwriter_fixture starlet::gx petari_scoped_new)
    add_test(NAME galaxy_native_charwriter COMMAND galaxy_native_charwriter_tests)
    set_tests_properties(galaxy_native_charwriter PROPERTIES TIMEOUT 60)
endif()
