add_library(petari_native_async_executor STATIC
    "${PETARI_SOURCE_DIR}/src/Game/System/FunctionAsyncExecutor.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/OSThreadWrapper.cpp")
target_link_libraries(petari_native_async_executor PUBLIC petari_native_heap petari_native_threads petari_native_video)
if(BUILD_TESTING)
    add_executable(petari_async_executor_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/function_async_executor_tests.cpp")
    target_link_libraries(petari_async_executor_test PRIVATE petari_native_async_executor petari_scoped_new)
    add_test(NAME petari_async_executor COMMAND petari_async_executor_test)
    set_tests_properties(petari_async_executor PROPERTIES TIMEOUT 60)
endif()
