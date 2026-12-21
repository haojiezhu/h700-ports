find_package(Threads REQUIRED)
add_library(galaxy_native_gx_sdk STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/graphics/native_gx_sdk.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/graphics/native_gx_texture.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/graphics/native_timg.cpp"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXAttr.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXTexture.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXGeometry.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXTransform.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXLight.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXBump.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXTev.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXPixel.c"
    "${CMAKE_CURRENT_LIST_DIR}/../src/graphics/native_gx_state.cpp")
target_link_libraries(galaxy_native_gx_sdk PUBLIC petari_headers starlet::gx Threads::Threads petari_native_heap galaxy_split_worker)
target_compile_definitions(galaxy_native_gx_sdk PUBLIC GALAXY_NATIVE_GX=1)
target_compile_features(galaxy_native_gx_sdk PUBLIC cxx_std_17)
target_compile_options(galaxy_native_gx_sdk PRIVATE $<$<COMPILE_LANGUAGE:C>:-fexceptions>)
set_property(TARGET galaxy_native_gx_sdk PROPERTY C_STANDARD 11)

if(BUILD_TESTING)
    add_library(galaxy_native_gx_state_contract OBJECT
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_state_c_contract.c"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_state_cpp_contract.cpp")
    target_link_libraries(galaxy_native_gx_state_contract PRIVATE petari_headers)
    set_property(TARGET galaxy_native_gx_state_contract PROPERTY C_STANDARD 11)
    add_executable(galaxy_native_gx_state_tests
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_state_tests.cpp"
        $<TARGET_OBJECTS:galaxy_native_gx_state_contract>)
    target_link_libraries(galaxy_native_gx_state_tests PRIVATE galaxy_native_gx_sdk)
    add_test(NAME galaxy_native_gx_state COMMAND galaxy_native_gx_state_tests)
    set_tests_properties(galaxy_native_gx_state PROPERTIES TIMEOUT 30)
    add_library(galaxy_native_gx_texture_c_contract OBJECT
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_texture_c_contract.c")
    target_link_libraries(galaxy_native_gx_texture_c_contract PRIVATE petari_headers)
    set_property(TARGET galaxy_native_gx_texture_c_contract PROPERTY C_STANDARD 11)
    add_executable(galaxy_native_gx_texture_tests
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_texture_tests.cpp"
        $<TARGET_OBJECTS:galaxy_native_gx_texture_c_contract>)
    target_link_libraries(galaxy_native_gx_texture_tests PRIVATE galaxy_native_gx_sdk starlet::gx)
    add_test(NAME galaxy_native_gx_texture COMMAND galaxy_native_gx_texture_tests)
    set_tests_properties(galaxy_native_gx_texture PROPERTIES TIMEOUT 30)
    add_executable(galaxy_native_gx_sdk_tests
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_sdk_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_sdk_c_contract.c")
    target_link_libraries(galaxy_native_gx_sdk_tests PRIVATE galaxy_native_gx_sdk starlet::gx)
    add_test(NAME galaxy_native_gx_sdk COMMAND galaxy_native_gx_sdk_tests)
    set_tests_properties(galaxy_native_gx_sdk PROPERTIES TIMEOUT 30)
endif()

if(BUILD_TESTING)
    add_executable(galaxy_native_gx_completion_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_completion_tests.cpp")
    target_link_libraries(galaxy_native_gx_completion_tests PRIVATE galaxy_native_gx_sdk petari_scoped_new petari_native_gx_startup petari_native_direct_print)
    if(APPLE)
        target_link_options(galaxy_native_gx_completion_tests PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(galaxy_native_gx_completion_tests PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME galaxy_native_gx_completion COMMAND galaxy_native_gx_completion_tests)
    set_tests_properties(galaxy_native_gx_completion PROPERTIES TIMEOUT 15)
endif()

if(BUILD_TESTING)
    add_executable(galaxy_native_efb_clear_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_efb_clear_tests.cpp")
    target_link_libraries(galaxy_native_efb_clear_tests PRIVATE galaxy_native_gx_sdk)
    add_test(NAME galaxy_native_efb_clear COMMAND galaxy_native_efb_clear_tests)
    set_tests_properties(galaxy_native_efb_clear PROPERTIES TIMEOUT 15)
    add_executable(galaxy_native_bloom_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_bloom_tests.cpp")
    target_link_libraries(galaxy_native_bloom_tests PRIVATE galaxy_native_gx_sdk petari_native_gx_startup petari_native_direct_print)
    if(APPLE)
        target_link_options(galaxy_native_bloom_tests PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(galaxy_native_bloom_tests PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME galaxy_native_bloom COMMAND galaxy_native_bloom_tests)
    set_tests_properties(galaxy_native_bloom PROPERTIES TIMEOUT 15)
    add_executable(galaxy_native_silhouette_tests
        "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_silhouette_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/DrawUtil.cpp")
    target_compile_options(galaxy_native_silhouette_tests PRIVATE -ffunction-sections -fdata-sections)
    target_link_libraries(galaxy_native_silhouette_tests PRIVATE galaxy_native_gx_sdk petari_native_math)
    if(APPLE)
        target_link_options(galaxy_native_silhouette_tests PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(galaxy_native_silhouette_tests PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME galaxy_native_silhouette COMMAND galaxy_native_silhouette_tests)
    set_tests_properties(galaxy_native_silhouette PROPERTIES TIMEOUT 15)
endif()

add_library(petari_native_direct_print STATIC "${PETARI_SOURCE_DIR}/src/JSystem/JUtility/JUTDirectPrint.cpp")
target_link_libraries(petari_native_direct_print PUBLIC petari_headers petari_native_system)
target_compile_options(petari_native_direct_print PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(galaxy_display_copy_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/display_copy_tests.cpp")
    target_link_libraries(galaxy_display_copy_tests PRIVATE galaxy_native_gx_sdk petari_native_gx_startup petari_native_direct_print)
    if(APPLE)
        target_link_options(galaxy_display_copy_tests PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(galaxy_display_copy_tests PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME galaxy_display_copy COMMAND galaxy_display_copy_tests)
endif()

if(BUILD_TESTING)
    add_executable(galaxy_texture_copy_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/texture_copy_tests.cpp")
    target_link_libraries(galaxy_texture_copy_tests PRIVATE galaxy_native_gx_sdk petari_native_gx_startup)
    if(APPLE)
        target_link_options(galaxy_texture_copy_tests PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(galaxy_texture_copy_tests PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME galaxy_texture_copy COMMAND galaxy_texture_copy_tests)
endif()
