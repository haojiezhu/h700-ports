add_library(galaxy_wsys STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/assets/wsys.cpp")
target_link_libraries(galaxy_wsys PUBLIC galaxy_assets)
add_library(petari_native_wave_banks STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_wave_banks.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASBasicWaveBank.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASSimpleWaveBank.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASWaveArcLoader.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASDvdThread.cpp")
target_link_libraries(petari_native_wave_banks PUBLIC galaxy_wsys petari_native_audio_heap petari_native_audio_archive petari_native_dsp petari_native_ai petari_native_dvd)
target_compile_options(petari_native_wave_banks PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_wsys_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_wsys_tests.cpp")
    target_link_libraries(petari_native_wsys_test PRIVATE petari_native_wave_banks petari_scoped_new)
    if(APPLE)
        target_link_options(petari_native_wsys_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_wsys_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_wsys COMMAND petari_native_wsys_test)
    set_tests_properties(petari_native_wsys PROPERTIES TIMEOUT 20)
endif()
