set(button_glyph_dir "${CMAKE_CURRENT_LIST_DIR}/../src/platform/button_glyphs")
file(GLOB button_glyphs CONFIGURE_DEPENDS "${button_glyph_dir}/*.pam")
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/button_glyphs.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DDIRECTORY=${button_glyph_dir}" "-DOUTPUT=${CMAKE_BINARY_DIR}/button_glyphs.cpp"
        -DNAMESPACE=galaxy::platform -DFUNCTION=button_glyph_file -P "${CMAKE_CURRENT_LIST_DIR}/EmbedFiles.cmake"
    DEPENDS ${button_glyphs} "${CMAKE_CURRENT_LIST_DIR}/EmbedFiles.cmake"
    VERBATIM)
add_library(galaxy_button_prompts STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/platform/button_prompts.cpp"
    "${CMAKE_BINARY_DIR}/button_glyphs.cpp")
target_link_libraries(galaxy_button_prompts PUBLIC petari_native_messages galaxy_port_options)
target_compile_options(galaxy_button_prompts PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(galaxy_button_prompts_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/button_prompts_tests.cpp")
    target_link_libraries(galaxy_button_prompts_test PRIVATE galaxy_button_prompts)
    add_test(NAME galaxy_button_prompts COMMAND galaxy_button_prompts_test)
endif()
