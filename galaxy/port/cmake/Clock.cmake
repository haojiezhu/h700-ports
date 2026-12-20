add_library(petari_native_clock STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_clock.cpp"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/os/OSTime.c")
target_link_libraries(petari_native_clock PUBLIC petari_headers petari_native_threads)
set_property(TARGET petari_native_clock PROPERTY C_STANDARD 11)
if(BUILD_TESTING)
    add_executable(petari_native_clock_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/native_clock_tests.cpp")
    target_link_libraries(petari_native_clock_test PRIVATE petari_native_clock)
    add_test(NAME petari_native_clock COMMAND petari_native_clock_test)
    set_tests_properties(petari_native_clock PROPERTIES TIMEOUT 30)
endif()
