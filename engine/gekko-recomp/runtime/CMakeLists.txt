set(GC_STARLET_DIR "${GEKKO_RECOMP_ROOT}/third_party/starlet" CACHE PATH "Starlet checkout")
# Dolphin's DSP interpreter as the audio DSP (GCRT_DSP_LLE, runtime/src/dsp_lle.hpp), from
# Starlet's DSP replayer; needs DOLPHIN_DIR. Development builds only: the result is GPL.
option(GC_DSP_LLE "Build Dolphin's DSP LLE into the runtime (needs DOLPHIN_DIR)" OFF)
if(GC_DSP_LLE)
    set(STARLET_DSP_REPLAY ON CACHE BOOL "" FORCE)
endif()
if(NOT TARGET starlet_gx)
    add_subdirectory("${GC_STARLET_DIR}" "${CMAKE_BINARY_DIR}/starlet" EXCLUDE_FROM_ALL)
endif()

add_library(gcrt STATIC
    src/boot.cpp
    src/cpu.cpp
    src/debug_wraps.cpp
    src/di.cpp
    src/dsp.cpp
    src/events.cpp
    src/exi.cpp
    src/fiber_aarch64.S
    src/gx.cpp
    src/gx_starlet.cpp
    src/input.cpp
    src/io.cpp
    src/light_maps.cpp
    src/memory.cpp
    src/natives.cpp
    src/os.cpp
    src/sampler.cpp
    src/si.cpp
    src/vi.cpp
    src/wii/boot.cpp
    src/wii/hollywood.cpp
    src/wii/remote.cpp)
target_include_directories(gcrt PUBLIC include PRIVATE src)
target_compile_features(gcrt PUBLIC cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(gcrt PUBLIC starlet_gx starlet_disc starlet_card starlet::dsp starlet::dsp_recording starlet::ios Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(gcrt PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
if(GC_DSP_LLE)
    target_sources(gcrt PRIVATE src/dsp_lle.cpp)
    target_link_libraries(gcrt PRIVATE dolphin_dsp_lle)
    target_compile_definitions(gcrt PRIVATE GCRT_DSP_LLE)
endif()

# gekko_recompile(<target> (DOL <dol> | DISC <iso>) [SYMBOLS <symbols.txt>] [CONFIG <cfg>] [FILES <n>]
#              [RECOMPILER <path>] [FLAGS <gekko-recomp flags>...])
# Recompiles a DOL at build time into a static library of C sources. Without SYMBOLS the
# recompiler finds the functions in the DOL.
function(gekko_recompile target)
    cmake_parse_arguments(GC "" "DOL;DISC;SYMBOLS;CONFIG;FILES;RECOMPILER" "FLAGS" ${ARGN})
    if(GC_DISC)
        set(input --disc "${GC_DISC}")
        set(GC_DOL "${GC_DISC}")
    else()
        set(input --dol "${GC_DOL}")
    endif()
    if(NOT GC_FILES)
        set(GC_FILES 64)
    endif()
    set(depends "${GC_DOL}")
    set(symbol_args)
    if(GC_SYMBOLS)
        list(APPEND symbol_args --symbols "${GC_SYMBOLS}")
        list(APPEND depends "${GC_SYMBOLS}")
    endif()
    if(NOT GEKKO_RECOMPILER)
        set(GEKKO_RECOMPILER $<TARGET_FILE:gekko-recomp>)
        list(APPEND depends gekko-recomp)
    else()
        list(APPEND depends "${GEKKO_RECOMPILER}")
    endif()
    set(out "${CMAKE_CURRENT_BINARY_DIR}/${target}-generated")
    file(MAKE_DIRECTORY "${out}")
    set(sources "${out}/recomp_table.c")
    math(EXPR last "${GC_FILES} - 1")
    foreach(n RANGE ${last})
        string(LENGTH "${n}" len)
        if(len EQUAL 1)
            set(n "00${n}")
        elseif(len EQUAL 2)
            set(n "0${n}")
        endif()
        list(APPEND sources "${out}/recomp_${n}.c")
    endforeach()
    set(config_args)
    if(GC_CONFIG)
        list(APPEND config_args --config "${GC_CONFIG}")
        list(APPEND depends "${GC_CONFIG}")
    endif()
    add_custom_command(
        OUTPUT ${sources} "${out}/recomp_funcs.h"
        COMMAND ${GEKKO_RECOMPILER} ${input} ${symbol_args} ${config_args}
                --out "${out}" --files ${GC_FILES} ${GC_FLAGS}
        DEPENDS ${depends}
        COMMENT "Recompiling ${GC_DOL}"
        VERBATIM)
    add_library(${target} STATIC ${sources} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/linked_program.cpp")
    target_include_directories(${target} PRIVATE "${out}")
    target_link_libraries(${target} PUBLIC gcrt)
    # Guest code keeps exact IEEE semantics: no contraction or reassociation.
    target_compile_options(${target} PRIVATE -O2 -ffp-contract=off -fno-strict-aliasing -w)
endfunction()
