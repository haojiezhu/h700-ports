if(BUILD_TESTING)
    add_executable(petari_native_game_contract_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_game_contract_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_game_contract_fixture.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/HashUtil.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Camera/CameraParamChunk.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Camera/CameraParamString.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Gravity/PlanetGravityManager.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Gravity/PlanetGravity.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Gravity/GravityInfo.cpp")
    target_link_libraries(petari_native_game_contract_test PRIVATE petari_native_math galaxy_native_gx_sdk)
    target_compile_options(petari_native_game_contract_test PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
    if(APPLE)
        target_link_options(petari_native_game_contract_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_game_contract_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_game_contract COMMAND petari_native_game_contract_test)
    set_tests_properties(petari_native_game_contract PROPERTIES TIMEOUT 30)
endif()

add_library(petari_native_star_pointer STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_star_pointer.cpp")
target_link_libraries(petari_native_star_pointer PUBLIC petari_native_math galaxy_native_gx_sdk)
target_compile_options(petari_native_star_pointer PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
if(BUILD_TESTING)
    add_executable(petari_native_star_pointer_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_star_pointer_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Screen/StarPointerDirector.cpp")
    target_compile_options(petari_native_star_pointer_test PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
    target_link_libraries(petari_native_star_pointer_test PRIVATE petari_native_star_pointer)
    if(APPLE)
        target_link_options(petari_native_star_pointer_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_star_pointer_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_star_pointer COMMAND petari_native_star_pointer_test)
endif()

add_library(petari_native_j2d_context STATIC
    "${PETARI_SOURCE_DIR}/src/JSystem/J2DGraph/J2DGrafContext.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/J2DGraph/J2DOrthoGraph.cpp")
target_link_libraries(petari_native_j2d_context PUBLIC petari_native_math galaxy_native_gx_sdk petari_native_aram_commands)
if(BUILD_TESTING)
    add_executable(petari_native_color_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_color_tests.cpp")
    target_link_libraries(petari_native_color_test PRIVATE petari_native_j2d_context starlet::gx)
    add_test(NAME petari_native_color COMMAND petari_native_color_test)
    set_tests_properties(petari_native_color PROPERTIES TIMEOUT 15)
endif()
