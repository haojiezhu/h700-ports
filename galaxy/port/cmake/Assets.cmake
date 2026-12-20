add_library(galaxy_assets STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/bytes.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/ast.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/yaz0.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/rarc.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/bcsv.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/jpac.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/kcl.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/rfl.cpp"
)
target_include_directories(galaxy_assets PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src")
target_compile_features(galaxy_assets PUBLIC cxx_std_17)
set_target_properties(galaxy_assets PROPERTIES CXX_EXTENSIONS OFF)

add_executable(galaxy_asset_inspect "${CMAKE_CURRENT_LIST_DIR}/../tools/assets/asset_inspect.cpp")
target_link_libraries(galaxy_asset_inspect PRIVATE galaxy_assets)

if(BUILD_TESTING)
    add_executable(galaxy_assets_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/assets/assets_tests.cpp")
    target_link_libraries(galaxy_assets_tests PRIVATE galaxy_assets)
    add_test(NAME galaxy_assets COMMAND galaxy_assets_tests)
    add_executable(galaxy_ast_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/assets/ast_tests.cpp")
    target_link_libraries(galaxy_ast_tests PRIVATE galaxy_assets)
    add_test(NAME galaxy_ast COMMAND galaxy_ast_tests)
    add_executable(galaxy_jpac_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/assets/jpac_tests.cpp")
    target_link_libraries(galaxy_jpac_tests PRIVATE galaxy_assets)
    add_test(NAME galaxy_jpac COMMAND galaxy_jpac_tests)
    add_executable(galaxy_kcl_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/assets/kcl_tests.cpp")
    target_link_libraries(galaxy_kcl_tests PRIVATE galaxy_assets)
    if(GALAXY_FILESYSTEM_SEPARATE)
        target_link_libraries(galaxy_kcl_tests PRIVATE stdc++fs)
    endif()
    add_test(NAME galaxy_kcl COMMAND galaxy_kcl_tests)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_test(NAME galaxy_asset_inspect_cli
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tests/assets/test_asset_inspect.py"
        "$<TARGET_FILE:galaxy_asset_inspect>")
endif()
