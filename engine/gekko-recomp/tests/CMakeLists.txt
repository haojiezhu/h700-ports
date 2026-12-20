# Disc reader check: compares an RVZ against its ISO byte for byte (needs both images).
add_executable(gc-disc-compare disc_compare.cpp)
target_link_libraries(gc-disc-compare PRIVATE starlet_disc)

# MEM1 write generations for the GX caches.
add_executable(gc-ram-tracking-test ram_tracking_run.cpp)
target_link_libraries(gc-ram-tracking-test PRIVATE gcrt)
add_test(NAME ram_tracking COMMAND gc-ram-tracking-test)

# Draw-sync tokens with EFB snapshots.
add_executable(gc-gx-sync-test gx_sync_run.cpp)
target_link_libraries(gc-gx-sync-test PRIVATE gcrt)
add_test(NAME gx_sync COMMAND gc-gx-sync-test)

# Draw rate: the game's draw pass and the GX thread agree on each frame.
add_executable(gc-draw-rate-test draw_rate_run.cpp)
target_link_libraries(gc-draw-rate-test PRIVATE gcrt)
add_test(NAME draw_rate COMMAND gc-draw-rate-test)

# Slipping retrace: late frames and the short ones after them.
add_executable(gc-vi-slip-test vi_slip_run.cpp)
target_link_libraries(gc-vi-slip-test PRIVATE gcrt)
add_test(NAME vi_slip COMMAND gc-vi-slip-test)

# DSP mailbox polls run due events.
add_executable(gc-dsp-poll-test dsp_poll_run.cpp)
target_link_libraries(gc-dsp-poll-test PRIVATE gcrt)
add_test(NAME dsp_poll COMMAND gc-dsp-poll-test)

# Wii: Hollywood's IPC registers with IOS, and the physical ranges of MEM1 and MEM2.
add_executable(gc-hollywood-test hollywood_run.cpp)
target_include_directories(gc-hollywood-test PRIVATE ../runtime/src)
target_link_libraries(gc-hollywood-test PRIVATE gcrt)
add_test(NAME hollywood COMMAND gc-hollywood-test)

# Input scripts.
add_executable(gc-input-test input_run.cpp)
target_link_libraries(gc-input-test PRIVATE gcrt)
add_test(NAME input_script COMMAND gc-input-test)

# RVZ test images: Starlet's pinned zstd with its compressor, read back by Starlet's reader.
set(gc_zstd_lib "${GC_STARLET_DIR}/third_party/zstd/lib")
file(GLOB gc_zstd_compress "${gc_zstd_lib}/compress/*.c")
add_library(gc_zstd_compress STATIC ${gc_zstd_compress})
target_link_libraries(gc_zstd_compress PUBLIC starlet_zstd)
add_executable(gc-rvz-zstd-test rvz_zstd_run.cpp)
target_link_libraries(gc-rvz-zstd-test PRIVATE starlet_disc gc_zstd_compress)
add_test(NAME rvz_zstd COMMAND gc-rvz-zstd-test "${CMAKE_CURRENT_BINARY_DIR}")
add_executable(gc-rvz-zstd rvz_tool.cpp)
target_link_libraries(gc-rvz-zstd PRIVATE starlet_disc gc_zstd_compress)

# Instruction tests: generated image -> gekko-recomp -> C -> runner.
if(TARGET gekko-recomp)
    add_executable(gc-ppc-gen ppc_gen.cpp)
    set(ppc_dir "${CMAKE_CURRENT_BINARY_DIR}/ppc")
    file(MAKE_DIRECTORY "${ppc_dir}")
    add_custom_command(OUTPUT "${ppc_dir}/tests.dol" "${ppc_dir}/symbols.txt"
        COMMAND gc-ppc-gen "${ppc_dir}/tests.dol" "${ppc_dir}/symbols.txt"
        DEPENDS gc-ppc-gen ppc_tests.hpp)
    gekko_recompile(gc_ppc_code DOL "${ppc_dir}/tests.dol" SYMBOLS "${ppc_dir}/symbols.txt" FILES 1 FLAGS --exact)
    add_executable(gc-ppc-tests ppc_run.cpp)
    target_link_libraries(gc-ppc-tests PRIVATE gc_ppc_code)
    add_test(NAME ppc_instructions COMMAND gc-ppc-tests)

    # Function discovery on a generated DOL.
    add_executable(gc-discover-test discover_run.cpp ../recompiler/discover.cpp ../recompiler/image.cpp
        ../recompiler/module_entries.cpp ../recompiler/ppc.cpp)
    target_include_directories(gc-discover-test PRIVATE ../recompiler)
    target_link_libraries(gc-discover-test PRIVATE starlet_disc)
    add_test(NAME discover COMMAND gc-discover-test)
endif()

# Batch triage: stop reasons read from headless output.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME triage COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/triage_test.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/triage.py")
endif()
