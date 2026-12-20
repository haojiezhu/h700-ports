add_library(petari_native_runtime_textures STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_texture_storage.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_bti.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JUtility/JUTTexture.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JUtility/JUTPalette.cpp")
target_link_libraries(petari_native_runtime_textures PUBLIC petari_native_gx_startup petari_native_heap petari_native_system petari_native_archive)
target_compile_options(petari_native_runtime_textures PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_runtime_texture_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_runtime_texture_tests.cpp")
    target_link_libraries(petari_native_runtime_texture_test PRIVATE petari_native_runtime_textures petari_scoped_new starlet::gx)
    if(GALAXY_FILESYSTEM_SEPARATE)
        target_link_libraries(petari_native_runtime_texture_test PRIVATE stdc++fs)
    endif()
    if(APPLE)
        target_link_options(petari_native_runtime_texture_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_runtime_texture_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_runtime_texture COMMAND petari_native_runtime_texture_test)
endif()
