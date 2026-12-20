add_library(petari_native_gx_startup STATIC
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXInit.c"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/gx/GXFrameBuf.c")
target_link_libraries(petari_native_gx_startup PUBLIC galaxy_native_gx_sdk petari_native_clock)
set_property(TARGET petari_native_gx_startup PROPERTY C_STANDARD 11)
target_compile_options(petari_native_gx_startup PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
if(BUILD_TESTING)
    add_executable(petari_native_gx_startup_test "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gx_startup_tests.cpp")
    target_link_libraries(petari_native_gx_startup_test PRIVATE petari_native_gx_startup starlet::gx)
    add_test(NAME petari_native_gx_startup COMMAND petari_native_gx_startup_test)
endif()
