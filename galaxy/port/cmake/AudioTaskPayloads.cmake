add_library(petari_audio_task_payload_layout OBJECT
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASAramStream.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASWaveArcLoader.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASResArcLoader.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAUSeqDataBlockMgr.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRThread.cpp")
target_link_libraries(petari_audio_task_payload_layout PRIVATE petari_native_audio_pools)
if(BUILD_TESTING)
    add_executable(petari_audio_task_payload_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/audio_task_payload_tests.cpp")
    target_link_libraries(petari_audio_task_payload_test PRIVATE petari_native_audio_pools)
    add_test(NAME petari_audio_task_payload COMMAND petari_audio_task_payload_test)
    set_tests_properties(petari_audio_task_payload PROPERTIES TIMEOUT 30)
endif()
