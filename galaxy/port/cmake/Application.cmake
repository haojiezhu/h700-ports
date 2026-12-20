add_library(galaxy_native_boot STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/application/native_boot.cpp")
target_link_libraries(galaxy_native_boot PUBLIC petari_native_game_memory petari_native_dvd
    petari_native_embedded petari_native_clock petari_native_video petari_native_archive petari_native_dsp petari_native_home_menu petari_native_diagnostics petari_native_input petari_native_system petari_native_alarm petari_native_ai)
target_compile_options(galaxy_native_boot PRIVATE -ffunction-sections -fdata-sections)
add_executable(galaxy_bootstrap_check "${CMAKE_CURRENT_LIST_DIR}/../src/application/bootstrap_check.cpp")
target_link_libraries(galaxy_bootstrap_check PRIVATE galaxy_native_boot petari_scoped_new)
add_executable(petari_game_link_check EXCLUDE_FROM_ALL "${CMAKE_CURRENT_LIST_DIR}/../src/application/game_link.cpp")
target_link_libraries(petari_game_link_check PRIVATE petari_native_game_objects petari_scoped_new ${petari_native_runtime_targets})
set(galaxy_link_targets galaxy_bootstrap_check petari_game_link_check)
if(BUILD_TESTING)
    add_executable(petari_track_envelope_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/track_envelope_tests.cpp")
    target_link_libraries(petari_track_envelope_test PRIVATE petari_native_game_objects petari_scoped_new ${petari_native_runtime_targets})
    list(APPEND galaxy_link_targets petari_track_envelope_test)
    add_test(NAME petari_track_envelope COMMAND petari_track_envelope_test)
    set_tests_properties(petari_track_envelope PROPERTIES TIMEOUT 10)
    find_package(Threads REQUIRED)
    add_executable(petari_track_list_thread_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/track_list_thread_tests.cpp")
    target_link_libraries(petari_track_list_thread_test PRIVATE petari_native_game_objects petari_scoped_new
        ${petari_native_runtime_targets} Threads::Threads)
    list(APPEND galaxy_link_targets petari_track_list_thread_test)
    add_test(NAME petari_track_list_threads COMMAND petari_track_list_thread_test)
    set_tests_properties(petari_track_list_threads PROPERTIES TIMEOUT 60)
    if(APPLE AND SDL_INPUT_LIBRARY)
        # The game objects link Homebrew's sdl2-compat, which loads SDL3 from its own directory.
        get_filename_component(galaxy_sdl_library_dir "${SDL_INPUT_LIBRARY}" DIRECTORY)
        set_tests_properties(petari_track_envelope petari_track_list_threads PROPERTIES
            ENVIRONMENT "DYLD_FALLBACK_LIBRARY_PATH=${galaxy_sdl_library_dir}")
    endif()
endif()
# The game itself: firmware SDL video, input and audio over the GLES renderer.
if(GALAXY_GLES AND GALAXY_SDL_AUDIO AND GALAXY_SDL_INPUT)
    # The release version and commit, rewritten on every build so log.txt names the exact source.
    add_custom_target(galaxy_version_source
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}" "-DVERSION=${PROJECT_VERSION}"
            "-DOUTPUT=${CMAKE_BINARY_DIR}/galaxy_version.cpp" -P "${CMAKE_CURRENT_LIST_DIR}/WriteVersion.cmake"
        BYPRODUCTS "${CMAKE_BINARY_DIR}/galaxy_version.cpp")
    add_executable(galaxy "${CMAKE_CURRENT_LIST_DIR}/../src/application/galaxy_main.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/application/test_mode.cpp" "${CMAKE_BINARY_DIR}/galaxy_version.cpp")
    add_dependencies(galaxy galaxy_version_source)
    target_include_directories(galaxy PRIVATE "${STARLET_GLES_INCLUDE_DIR}" "${STARLET_SDL2_INCLUDE_DIR}")
    target_link_libraries(galaxy PRIVATE galaxy_native_boot starlet::gx_gles galaxy_native_gx_sdk galaxy_sdl_audio
        galaxy_sdl_input galaxy_overlay galaxy_port_options petari_native_game_objects petari_scoped_new ${petari_native_runtime_targets} ${CMAKE_DL_LIBS})
    if(NOT APPLE)
        # Fatal-signal reports name this ID, which matches a report to its unstripped build.
        target_link_options(galaxy PRIVATE -Wl,--build-id=sha1)
    endif()
    list(APPEND galaxy_link_targets galaxy)
endif()
foreach(target IN LISTS galaxy_link_targets)
    if(APPLE)
        target_link_options(${target} PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(${target} PRIVATE -Wl,--gc-sections)
    endif()
endforeach()
