set(galaxy_setup_generated "${CMAKE_BINARY_DIR}/generated")
set(galaxy_setup_contract "${galaxy_setup_generated}/setup/embedded_contract.hpp")
add_custom_command(OUTPUT "${galaxy_setup_contract}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${galaxy_setup_generated}/setup"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/extract_embedded_assets.py" --emit-header "${galaxy_setup_contract}"
    DEPENDS "${CMAKE_SOURCE_DIR}/tools/extract_embedded_assets.py" "${CMAKE_SOURCE_DIR}/third_party/petari.lock.json"
        "${CMAKE_SOURCE_DIR}/third_party/petari/config/RMGE01/config.yml"
        "${CMAKE_SOURCE_DIR}/third_party/petari/config/RMGE01/symbols.txt"
        "${CMAKE_SOURCE_DIR}/third_party/petari/config/RMGP01/config.yml"
        "${CMAKE_SOURCE_DIR}/third_party/petari/config/RMGP01/symbols.txt"
    VERBATIM)
add_library(galaxy_setup STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/setup/prepare.cpp"
    "${galaxy_setup_contract}")
target_include_directories(galaxy_setup PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src" "${galaxy_setup_generated}")
target_link_libraries(galaxy_setup PUBLIC starlet::disc)
add_executable(galaxy-setup "${CMAKE_CURRENT_LIST_DIR}/../src/setup/galaxy_setup.cpp")
target_link_libraries(galaxy-setup PRIVATE galaxy_setup)

if(BUILD_TESTING)
    add_executable(galaxy_setup_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/setup/setup_tests.cpp")
    target_link_libraries(galaxy_setup_tests PRIVATE galaxy_setup)
    add_test(NAME galaxy_setup COMMAND galaxy_setup_tests)
endif()
