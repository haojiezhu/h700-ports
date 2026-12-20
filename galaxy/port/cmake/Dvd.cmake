add_library(petari_native_dvd STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_dvd.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRDvdFile.cpp")
target_link_libraries(petari_native_dvd PUBLIC galaxy_disc petari_native_heap petari_headers)
if(BUILD_TESTING)
    add_executable(petari_native_dvd_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/native_dvd_tests.cpp")
    target_link_libraries(petari_native_dvd_test PRIVATE petari_native_dvd petari_scoped_new)
    add_test(NAME petari_native_dvd COMMAND petari_native_dvd_test)
    set_tests_properties(petari_native_dvd PROPERTIES TIMEOUT 60)
endif()
