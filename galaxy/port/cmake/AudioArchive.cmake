add_library(petari_native_audio_archive STATIC
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAUAudioArcInterpreter.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_audio_archive.cpp")
target_link_libraries(petari_native_audio_archive PUBLIC petari_native_archive)
if(BUILD_TESTING)
    add_executable(petari_audio_archive_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/audio_archive_tests.cpp")
    target_link_libraries(petari_audio_archive_test PRIVATE petari_native_audio_archive)
    add_test(NAME petari_audio_archive COMMAND petari_audio_archive_test)
    set_tests_properties(petari_audio_archive PROPERTIES TIMEOUT 10)
endif()
