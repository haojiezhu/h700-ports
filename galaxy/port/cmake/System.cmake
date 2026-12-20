add_library(galaxy_port_options STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/platform/port_options.cpp")
target_include_directories(galaxy_port_options PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src")
if(BUILD_TESTING)
    add_executable(galaxy_port_options_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/port_options_tests.cpp")
    target_link_libraries(galaxy_port_options_test PRIVATE galaxy_port_options)
    add_test(NAME galaxy_port_options COMMAND galaxy_port_options_test)
endif()
add_library(petari_native_system STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_system.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_nand.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_offline_nwc24.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_lifecycle.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/cutscene_skip.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/second_screen_status.cpp")
target_link_libraries(petari_native_system PUBLIC petari_headers petari_native_threads starlet::nand)
target_compile_options(petari_native_system PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_native_system_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/native_system_tests.cpp")
    target_link_libraries(petari_native_system_test PRIVATE petari_native_system)
    add_test(NAME petari_native_system COMMAND petari_native_system_test)
    add_executable(galaxy_cutscene_skip_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/cutscene_skip_tests.cpp")
    target_link_libraries(galaxy_cutscene_skip_test PRIVATE petari_native_system)
    add_test(NAME galaxy_cutscene_skip COMMAND galaxy_cutscene_skip_test)
endif()
