add_library(petari_native_gd STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/graphics/native_gd.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/J3DGraphBase/J3DGD.cpp")
foreach(unit GDGeometry GDIndirect GDLight GDPixel GDTev GDTexture GDTransform)
    target_sources(petari_native_gd PRIVATE "${PETARI_SOURCE_DIR}/src/RVL_SDK/gd/${unit}.c")
endforeach()
target_link_libraries(petari_native_gd PUBLIC galaxy_native_gx_sdk petari_native_math)
set_property(TARGET petari_native_gd PROPERTY C_STANDARD 11)
if(BUILD_TESTING)
    add_executable(petari_native_gd_tests "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics/native_gd_tests.cpp")
    target_link_libraries(petari_native_gd_tests PRIVATE petari_native_gd starlet::gx)
    add_test(NAME petari_native_gd COMMAND petari_native_gd_tests)
    set_tests_properties(petari_native_gd PROPERTIES TIMEOUT 30)
endif()
