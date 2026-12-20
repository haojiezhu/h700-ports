find_package(Threads REQUIRED)
add_library(petari_native_threads STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_threads.cpp")
target_link_libraries(petari_native_threads PUBLIC petari_headers Threads::Threads)
target_include_directories(petari_native_threads PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src")
if(BUILD_TESTING)
    add_executable(petari_native_threads_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/native_threads_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRThread.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASTaskThread.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/OSThreadWrapper.cpp")
    target_link_libraries(petari_native_threads_test PRIVATE petari_native_threads petari_native_audio_pools petari_scoped_new)
    add_test(NAME petari_native_threads COMMAND petari_native_threads_test)
    set_tests_properties(petari_native_threads PROPERTIES TIMEOUT 45)
endif()
