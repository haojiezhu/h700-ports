add_library(galaxy_ibnk STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/assets/ibnk.cpp")
target_link_libraries(galaxy_ibnk PUBLIC galaxy_assets)
add_library(petari_native_instrument_banks STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_instrument_banks.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASBasicBank.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASBasicInst.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASDrumSet.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASInstRand.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASInstSense.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JMath/random.cpp")
target_link_libraries(petari_native_instrument_banks PUBLIC galaxy_ibnk petari_native_audio_archive petari_native_audio_heap petari_native_audio_memory)
target_compile_options(petari_native_instrument_banks PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_ibnk_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_ibnk_tests.cpp")
    target_link_libraries(petari_native_ibnk_test PRIVATE petari_native_instrument_banks petari_native_game_memory petari_scoped_new)
    if(APPLE)
        target_link_options(petari_native_ibnk_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_ibnk_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_ibnk COMMAND petari_native_ibnk_test)
    set_tests_properties(petari_native_ibnk PROPERTIES TIMEOUT 20)
endif()
