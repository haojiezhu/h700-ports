# Replays DSP recordings through Dolphin's DSP LLE interpreter (docs/DSP-replay.md).
# DOLPHIN_DIR is a Dolphin checkout (fetch_dolphin.sh); its DSP code is GPL-2.0-or-later.
set(DOLPHIN_DIR "" CACHE PATH "Dolphin source checkout for the DSP replayer")
if(NOT EXISTS "${DOLPHIN_DIR}/Source/Core/Core/DSP/DSPCore.cpp")
    message(FATAL_ERROR "STARLET_DSP_REPLAY needs DOLPHIN_DIR (tools/dsp_replay/fetch_dolphin.sh)")
endif()
find_package(fmt REQUIRED)
set(dsp "${DOLPHIN_DIR}/Source/Core/Core/DSP")
add_library(dolphin_dsp_lle STATIC
    ${dsp}/DSPAccelerator.cpp ${dsp}/DSPAnalyzer.cpp ${dsp}/DSPCore.cpp ${dsp}/DSPHWInterface.cpp
    ${dsp}/DSPMemoryMap.cpp ${dsp}/DSPStacks.cpp ${dsp}/DSPTables.cpp ${dsp}/Jit/DSPEmitterBase.cpp
    ${dsp}/Interpreter/DSPIntArithmetic.cpp ${dsp}/Interpreter/DSPIntBranch.cpp
    ${dsp}/Interpreter/DSPInterpreter.cpp ${dsp}/Interpreter/DSPIntExtOps.cpp
    ${dsp}/Interpreter/DSPIntLoadStore.cpp ${dsp}/Interpreter/DSPIntMisc.cpp
    ${dsp}/Interpreter/DSPIntMultiplier.cpp ${dsp}/Interpreter/DSPIntTables.cpp
)
# The shims come first: they replace Dolphin's logging, memory and system services.
target_include_directories(dolphin_dsp_lle SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/shim" "${DOLPHIN_DIR}/Source/Core")
target_compile_features(dolphin_dsp_lle PUBLIC cxx_std_20)
target_compile_options(dolphin_dsp_lle PRIVATE -w)
target_link_libraries(dolphin_dsp_lle PUBLIC fmt::fmt)

add_executable(dsp-replay dsp_replay.cpp)
target_link_libraries(dsp-replay PRIVATE dolphin_dsp_lle starlet::dsp_recording)
