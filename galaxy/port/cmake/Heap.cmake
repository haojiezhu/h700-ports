find_package(Threads REQUIRED)
add_library(petari_native_heap STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_heap.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRHeap.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRExpHeap.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRDisposer.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JSupport/JSUList.cpp")
target_link_libraries(petari_native_heap PUBLIC petari_headers Threads::Threads petari_native_threads)
target_include_directories(petari_native_heap PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src")
add_library(petari_scoped_new OBJECT "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_heap_new.cpp")
target_link_libraries(petari_scoped_new PUBLIC petari_native_heap)
if(BUILD_TESTING)
    add_executable(petari_heap_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/heap_tests.cpp")
    target_link_libraries(petari_heap_test PRIVATE petari_native_heap)
    add_test(NAME petari_heap COMMAND petari_heap_test)
    add_executable(petari_heap_new_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/heap_new_tests.cpp")
    target_link_libraries(petari_heap_new_test PRIVATE petari_scoped_new)
    add_test(NAME petari_heap_new COMMAND petari_heap_new_test)
    set_tests_properties(petari_heap petari_heap_new PROPERTIES TIMEOUT 60)
endif()
