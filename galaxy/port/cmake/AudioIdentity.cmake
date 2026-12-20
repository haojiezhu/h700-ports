add_library(petari_native_audio_identity STATIC
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAISound.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAISoundHandles.cpp")
target_link_libraries(petari_native_audio_identity PUBLIC petari_headers)
target_compile_options(petari_native_audio_identity PRIVATE -ffunction-sections -fdata-sections)
add_library(petari_audio_identity_callers OBJECT
    "${PETARI_SOURCE_DIR}/src/Game/AudioLib/AudAnmSoundObject.cpp")
target_link_libraries(petari_audio_identity_callers PRIVATE petari_native_audio_identity)
if(BUILD_TESTING)
    add_executable(petari_audio_identity_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/audio_identity_tests.cpp")
    target_link_libraries(petari_audio_identity_test PRIVATE petari_native_audio_identity)
    if(APPLE)
        target_link_options(petari_audio_identity_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_audio_identity_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_audio_identity COMMAND petari_audio_identity_test)
    set_tests_properties(petari_audio_identity PROPERTIES TIMEOUT 10)
endif()
