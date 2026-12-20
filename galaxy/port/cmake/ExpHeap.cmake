add_library(petari_native_exp_heap STATIC
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mem/mem_expHeap.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mem/mem_heapCommon.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mem/mem_list.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mem/mem_allocator.c")
target_link_libraries(petari_native_exp_heap PUBLIC petari_headers petari_native_threads)
set_property(TARGET petari_native_exp_heap PROPERTY C_STANDARD 11)
if(BUILD_TESTING)
    add_executable(petari_native_exp_heap_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_exp_heap_tests.cpp")
    target_link_libraries(petari_native_exp_heap_test PRIVATE petari_native_exp_heap)
    add_test(NAME petari_native_exp_heap COMMAND petari_native_exp_heap_test)
endif()
