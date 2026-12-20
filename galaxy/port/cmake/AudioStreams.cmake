add_library(petari_native_audio_streams STATIC
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAIStream.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAIStreamMgr.cpp")
target_link_libraries(petari_native_audio_streams PUBLIC petari_native_game_memory)
target_compile_options(petari_native_audio_streams PRIVATE -ffunction-sections -fdata-sections)
