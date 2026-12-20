add_library(petari_native_aram_commands STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_aram_commands.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_decomp.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRAramPiece.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRDecomp.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRThread.cpp")
target_link_libraries(petari_native_aram_commands PUBLIC petari_native_game_memory petari_native_archive)
target_compile_options(petari_native_aram_commands PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_aram_commands_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/aram_commands_tests.cpp")
    target_link_libraries(petari_aram_commands_test PRIVATE petari_native_aram_commands petari_scoped_new)
    if(APPLE)
        target_link_options(petari_aram_commands_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_aram_commands_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_aram_commands COMMAND petari_aram_commands_test)
    set_tests_properties(petari_aram_commands PROPERTIES TIMEOUT 15)
endif()
