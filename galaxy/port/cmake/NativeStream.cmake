add_library(petari_native_stream STATIC
    "${PETARI_SOURCE_DIR}/src/JSystem/JSupport/JSUMemoryStream.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JSupport/JSUInputStream.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JSupport/JSUOutputStream.cpp")
target_link_libraries(petari_native_stream PUBLIC petari_headers)

if(BUILD_TESTING)
    add_executable(petari_native_stream_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_stream_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/MathUtil.cpp")
    target_link_libraries(petari_native_stream_test PRIVATE petari_native_stream petari_native_math)
    target_compile_options(petari_native_stream_test PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
    if(APPLE)
        target_link_options(petari_native_stream_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_stream_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_stream COMMAND petari_native_stream_test)
endif()
