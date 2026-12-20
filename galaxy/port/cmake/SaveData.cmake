if(BUILD_TESTING)
    add_executable(petari_native_save_chunk_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/save_chunk_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/BinaryDataChunkHolder.cpp")
    target_link_libraries(petari_native_save_chunk_test PRIVATE petari_native_memory)
    target_compile_options(petari_native_save_chunk_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_save_chunk_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_save_chunk_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_save_chunk COMMAND petari_native_save_chunk_test)
endif()
