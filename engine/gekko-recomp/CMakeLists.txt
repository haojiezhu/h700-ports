cmake_minimum_required(VERSION 3.20)
project(gekko_recomp C CXX ASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(GEKKO_RECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
include(cmake/Profile.cmake)

# The recompiler runs on the build machine. Cross builds take a prebuilt one
# through GEKKO_RECOMPILER instead.
option(GC_BUILD_RECOMPILER "Build the gekko-recomp tool" ON)
if(GC_BUILD_RECOMPILER)
    add_executable(gekko-recomp
        recompiler/main.cpp
        recompiler/discover.cpp
        recompiler/emit.cpp
        recompiler/image.cpp
        recompiler/ppc.cpp)
    add_executable(gcdiscover
        recompiler/discover_main.cpp
        recompiler/discover.cpp
        recompiler/module_entries.cpp
        recompiler/image.cpp
        recompiler/ppc.cpp)
    target_link_libraries(gcdiscover PRIVATE starlet_disc)
endif()

add_subdirectory(runtime)

# The SDL2 + OpenGL ES frontend, for targets with SDL2 and Starlet's GLES renderer.
option(GC_FRONTEND "Build the SDL2/GLES frontend" OFF)
if(GC_FRONTEND)
    find_path(SDL2_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2 REQUIRED)
    find_library(SDL2_LIBRARY NAMES SDL2 SDL2-2.0 REQUIRED)
    add_library(gcrt_frontend STATIC frontend/src/frontend.cpp recompiler/module_entries.cpp)
    target_include_directories(gcrt_frontend PUBLIC frontend/include PRIVATE "${SDL2_INCLUDE_DIR}")
    target_link_libraries(gcrt_frontend PUBLIC gcrt starlet_gx_gles starlet::host "${SDL2_LIBRARY}")
    if(GC_PROFILE_GENERATE)
        # The instrumented objects do not reference the runtime's start-up registration themselves.
        target_link_options(gcrt_frontend PUBLIC -Wl,-u,__llvm_profile_runtime "${GC_PROFILE_RUNTIME}")
    endif()

    # The settings menu and performance overlay (sbc-port-overlay), built in when its checkout exists.
    set(SPO_DIR "${GEKKO_RECOMP_ROOT}/third_party/sbc-port-overlay" CACHE PATH "sbc-port-overlay checkout")
    if(EXISTS "${SPO_DIR}/CMakeLists.txt")
        set(SPO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(SPO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(SPO_BUILD_SDL2 OFF CACHE BOOL "" FORCE)
        add_subdirectory("${SPO_DIR}" sbc-port-overlay EXCLUDE_FROM_ALL)
        # The SDL2 event adapter is one C file; compiling it here avoids the library's pkg-config lookup.
        target_sources(gcrt_frontend PRIVATE "${SPO_DIR}/src/sdl2.c")
        target_link_libraries(gcrt_frontend PUBLIC spo::static)
        target_compile_definitions(gcrt_frontend PRIVATE PORT_HAS_OVERLAY)
    endif()
endif()

option(GC_TESTS "Build gekko-recomp tests" ${PROJECT_IS_TOP_LEVEL})
if(GC_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Development: a headless runner for one game's DOL.
set(GC_GAME_DOL "" CACHE FILEPATH "DOL to recompile into gc-headless")
set(GC_GAME_SYMBOLS "" CACHE FILEPATH "dtk symbols.txt for GC_GAME_DOL; empty: functions found in the DOL")
set(GC_GAME_CONFIG "" CACHE FILEPATH "gekko-recomp configuration for GC_GAME_DOL")
if(GC_GAME_DOL)
    gekko_recompile(gc_game DOL "${GC_GAME_DOL}" SYMBOLS "${GC_GAME_SYMBOLS}" CONFIG "${GC_GAME_CONFIG}")
    option(GC_GAME_WATCH "Compile store watchpoints into the headless game code" OFF)
    if(GC_GAME_WATCH)
        target_compile_definitions(gc_game PRIVATE GC_WATCH)
    endif()
    option(GC_GAME_VIRTUAL_TIME "Count back-edges for deterministic runs (GCRT_VIRTUAL_TIME=1)" OFF)
    if(GC_GAME_VIRTUAL_TIME)
        target_compile_definitions(gc_game PRIVATE GC_VIRTUAL_TIME)
    endif()
    add_executable(gc-headless tools/headless.cpp)
    target_link_libraries(gc-headless PRIVATE gc_game)
endif()
include(cmake/gcbe.cmake)
# With the backend, the frontend can translate the player's disc at first launch.
if(GC_FRONTEND AND TARGET gcbe_loader)
    target_link_libraries(gcrt_frontend PUBLIC gcbe_modules)
    target_compile_definitions(gcrt_frontend PUBLIC GCRT_WITH_GCBE)
endif()
