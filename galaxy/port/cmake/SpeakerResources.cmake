add_library(petari_native_speaker_resources STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_speaker_resources.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Speaker/SpkData.cpp")
target_link_libraries(petari_native_speaker_resources PUBLIC petari_native_archive petari_native_audio_archive)
if(BUILD_TESTING)
    add_executable(petari_speaker_resources_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/speaker_resource_tests.cpp")
    target_link_libraries(petari_speaker_resources_test PRIVATE petari_native_speaker_resources petari_scoped_new)
    add_test(NAME petari_speaker_resources COMMAND petari_speaker_resources_test)
    set_tests_properties(petari_speaker_resources PROPERTIES TIMEOUT 15)
endif()
