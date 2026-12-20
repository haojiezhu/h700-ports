# PETARI_SOURCE_DIR must name the generated, patched tree.
if(NOT EXISTS "${PETARI_SOURCE_DIR}/libs/RVL_SDK/include/revolution/types.h")
    message(FATAL_ERROR "Prepare the pinned Petari tree before including PetariSources.cmake")
endif()

add_library(petari_headers INTERFACE)
target_include_directories(petari_headers INTERFACE
    "${CMAKE_SOURCE_DIR}/src"
    "${PETARI_SOURCE_DIR}/libs"
    "${PETARI_SOURCE_DIR}/include"
    "${PETARI_SOURCE_DIR}/libs/JSystem/include"
    "${PETARI_SOURCE_DIR}/libs/RVL_SDK/include"
    "${PETARI_SOURCE_DIR}/libs/nw4r/include"
    "${PETARI_SOURCE_DIR}/libs/RVLFaceLib/include"
    "${PETARI_SOURCE_DIR}/libs/Runtime/include"
)
target_compile_features(petari_headers INTERFACE cxx_std_17)
# Match pinned Petari configure.py; undefined region symbols select wrong branches.
file(READ "${CMAKE_SOURCE_DIR}/third_party/petari.lock.json" petari_lock)
string(JSON petari_region GET "${petari_lock}" region)
if(NOT petari_region STREQUAL "RMGE01")
    message(FATAL_ERROR "The native data/runtime contract currently supports RMGE01 only")
endif()
target_compile_definitions(petari_headers INTERFACE
    RMGJ01=0 RMGE01=1 RMGP01=2 RMGK01=3 SHIELD=4 VERSION=RMGE01)
# Legacy register annotations have no semantics on the native compiler.
target_compile_options(petari_headers INTERFACE
    "$<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang,GNU>:-fsigned-char>"
    "$<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-fsigned-char>"
    "$<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-Wno-register>"
)

# These are census categories, not lists of sources approved for linking.
file(GLOB_RECURSE PETARI_GAME_SOURCES CONFIGURE_DEPENDS
    "${PETARI_SOURCE_DIR}/src/Game/*.cpp")
file(GLOB_RECURSE PETARI_ENGINE_SOURCES CONFIGURE_DEPENDS
    "${PETARI_SOURCE_DIR}/src/JSystem/*.cpp")
file(GLOB_RECURSE PETARI_NW4R_SOURCES CONFIGURE_DEPENDS
    "${PETARI_SOURCE_DIR}/src/nw4r/*.cpp")
file(GLOB_RECURSE PETARI_FACE_SOURCES CONFIGURE_DEPENDS
    "${PETARI_SOURCE_DIR}/src/RVLFaceLib/*.c")
file(GLOB_RECURSE PETARI_PLATFORM_REPLACEMENT_SOURCES CONFIGURE_DEPENDS
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/*.c")
file(GLOB_RECURSE PETARI_COMPILER_RUNTIME_EXCLUDED_SOURCES CONFIGURE_DEPENDS
    "${PETARI_SOURCE_DIR}/src/MSL_C/*"
    "${PETARI_SOURCE_DIR}/src/Runtime/*"
    "${PETARI_SOURCE_DIR}/src/MetroTRK/*")

# Native object coverage used by the ABI tests. Grow only with reviewed seams.
set(PETARI_ABI_TEST_SOURCES
    "${PETARI_SOURCE_DIR}/src/JSystem/JSupport/JSUList.cpp"
)

if(BUILD_TESTING)
    add_executable(petari_abi_test
        "${CMAKE_SOURCE_DIR}/tests/abi/native_types.cpp"
        "${CMAKE_SOURCE_DIR}/tests/abi/types_c.c"
        ${PETARI_ABI_TEST_SOURCES})
    target_link_libraries(petari_abi_test PRIVATE petari_headers)
    set_property(TARGET petari_abi_test PROPERTY C_STANDARD 11)
    add_test(NAME petari_abi COMMAND petari_abi_test)

    add_executable(petari_matrix_lookup_test
        "${CMAKE_SOURCE_DIR}/tests/abi/matrix_lookup.cpp")
    target_link_libraries(petari_matrix_lookup_test PRIVATE petari_headers)
    add_test(NAME petari_matrix_lookup COMMAND petari_matrix_lookup_test)
endif()

if(BUILD_TESTING)
    add_executable(petari_stdlib_test "${CMAKE_SOURCE_DIR}/tests/abi/stdlib_contract.cpp")
    target_link_libraries(petari_stdlib_test PRIVATE petari_headers)
    add_test(NAME petari_stdlib COMMAND petari_stdlib_test)
endif()

add_library(petari_native_math STATIC
    "${CMAKE_SOURCE_DIR}/src/compat/native_math.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JMath/JMath.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JMath/JMATrigonometric.cpp")
target_link_libraries(petari_native_math PUBLIC petari_headers)
target_include_directories(petari_native_math PUBLIC "${CMAKE_SOURCE_DIR}/src")
# Native instruction replacements spell fused operations explicitly.
target_compile_options(petari_native_math PRIVATE
    "$<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-ffp-contract=off>")

if(BUILD_TESTING)
    add_executable(petari_native_math_test "${CMAKE_SOURCE_DIR}/tests/abi/native_math_tests.cpp")
    target_link_libraries(petari_native_math_test PRIVATE petari_native_math)
    target_compile_options(petari_native_math_test PRIVATE
        "$<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-ffp-contract=off>")
    add_test(NAME petari_native_math COMMAND petari_native_math_test)
endif()

if(BUILD_TESTING)
    add_executable(petari_fast_cast_test
        "${CMAKE_SOURCE_DIR}/tests/abi/fast_cast.cpp"
        "${CMAKE_SOURCE_DIR}/tests/abi/fast_cast_c.c")
    target_link_libraries(petari_fast_cast_test PRIVATE petari_headers)
    set_property(TARGET petari_fast_cast_test PROPERTY C_STANDARD 11)
    add_test(NAME petari_fast_cast COMMAND petari_fast_cast_test)
endif()

if(BUILD_TESTING)
    add_executable(petari_nerve_linkage_test
        "${CMAKE_SOURCE_DIR}/tests/abi/nerve_link_a.cpp"
        "${CMAKE_SOURCE_DIR}/tests/abi/nerve_link_b.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/LiveActor/Nerve.cpp")
    target_link_libraries(petari_nerve_linkage_test PRIVATE petari_headers)
    add_test(NAME petari_nerve_linkage COMMAND petari_nerve_linkage_test)
endif()

if(BUILD_TESTING)
    add_executable(petari_functional_test "${CMAKE_SOURCE_DIR}/tests/abi/functional_contract.cpp")
    target_link_libraries(petari_functional_test PRIVATE petari_headers)
    add_test(NAME petari_functional COMMAND petari_functional_test)
endif()

add_library(petari_native_sequence STATIC "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASSeqReader.cpp")
target_link_libraries(petari_native_sequence PUBLIC petari_headers)
if(BUILD_TESTING)
    add_executable(petari_sequence_reader_test "${CMAKE_SOURCE_DIR}/tests/abi/sequence_reader.cpp")
    target_link_libraries(petari_sequence_reader_test PRIVATE petari_native_sequence)
    add_test(NAME petari_sequence_reader COMMAND petari_sequence_reader_test)
endif()
if(BUILD_TESTING)
    add_executable(petari_game_byte_order_test "${CMAKE_SOURCE_DIR}/tests/abi/game_byte_order_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Player/GhostPacket.cpp")
    target_link_libraries(petari_game_byte_order_test PRIVATE petari_headers)
    add_test(NAME petari_game_byte_order COMMAND petari_game_byte_order_test)
endif()
