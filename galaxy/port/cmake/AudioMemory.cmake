add_library(petari_native_audio_memory STATIC
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASCalc.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_audio_memory.cpp")
target_link_libraries(petari_native_audio_memory PUBLIC petari_headers)
if(BUILD_TESTING)
    add_executable(petari_audio_memory_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/audio_memory_tests.cpp")
    target_link_libraries(petari_audio_memory_test PRIVATE petari_native_audio_memory)
    add_test(NAME petari_audio_memory COMMAND petari_audio_memory_test)
    set_tests_properties(petari_audio_memory PROPERTIES TIMEOUT 10)
endif()
