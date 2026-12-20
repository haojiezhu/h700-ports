target_sources(petari_native_math PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_matrix.cpp"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mtx/mtx.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mtx/mtx44.c")
target_compile_options(petari_native_math PRIVATE
    "$<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang,GNU>:-ffp-contract=off>")

if(BUILD_TESTING)
    add_executable(petari_native_matrix_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_matrix_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_matrix_c_contract.c")
    target_link_libraries(petari_native_matrix_test PRIVATE petari_native_math)
    target_compile_options(petari_native_matrix_test PRIVATE -ffp-contract=off)
    add_test(NAME petari_native_matrix COMMAND petari_native_matrix_test)
endif()

set_source_files_properties("${PETARI_SOURCE_DIR}/src/RVL_SDK/mtx/quat.c" PROPERTIES LANGUAGE CXX)
target_sources(petari_native_math PRIVATE
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mtx/quat.c"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_runtime_math.cpp")
if(BUILD_TESTING)
    add_executable(petari_runtime_math_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/runtime_math_tests.cpp")
    target_link_libraries(petari_runtime_math_test PRIVATE petari_native_math)
    add_test(NAME petari_runtime_math COMMAND petari_runtime_math_test)
    set_tests_properties(petari_runtime_math PROPERTIES TIMEOUT 10)
endif()
