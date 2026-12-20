add_library(petari_native_dsp STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_dsp.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASDSPInterface.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASAiCtrl.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/dsptask.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/dspproc.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/osdsp.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/osdsp_task.cpp")
target_link_libraries(petari_native_dsp PUBLIC petari_native_game_memory petari_native_audio_memory petari_native_audio_pools
    petari_native_heap petari_native_threads petari_native_diagnostics starlet::dsp starlet::dsp_recording)
target_compile_options(petari_native_dsp PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_dsp_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_dsp_tests.cpp")
    target_link_libraries(petari_native_dsp_test PRIVATE petari_native_dsp)
    if(APPLE)
        target_link_options(petari_native_dsp_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_dsp_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_dsp COMMAND petari_native_dsp_test)
    set_tests_properties(petari_native_dsp PROPERTIES TIMEOUT 20)
endif()
