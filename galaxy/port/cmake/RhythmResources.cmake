add_library(petari_native_rhythm_resources STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_rhythm_resources.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/RhythmLib/AudChordInfo.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/RhythmLib/AudMePlayer.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/AudioLib/AudRemixMgr.cpp")
target_link_libraries(petari_native_rhythm_resources PUBLIC petari_native_archive petari_native_audio_pools)
target_compile_options(petari_native_rhythm_resources PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_rhythm_resources_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/rhythm_resource_tests.cpp")
    target_link_libraries(petari_rhythm_resources_test PRIVATE petari_native_rhythm_resources petari_scoped_new)
    if(APPLE)
        target_link_options(petari_rhythm_resources_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_rhythm_resources_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_rhythm_resources COMMAND petari_rhythm_resources_test)
    set_tests_properties(petari_rhythm_resources PROPERTIES TIMEOUT 10)
endif()
