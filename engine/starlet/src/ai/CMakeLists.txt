# The audio interface DMA for SDK-level ports, played through starlet::host's AudioOutput. C++17; the SDK target is Linux only.
if(NOT TARGET starlet::host)
    return()
endif()
# starlet::ai_model is the DMA model alone: its port defines starlet::ai::platform
# (include/starlet/ai/platform.hpp) and the SDK functions.
add_library(starlet_ai_model STATIC ai.cpp)
add_library(starlet::ai_model ALIAS starlet_ai_model)
target_include_directories(starlet_ai_model PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(starlet_ai_model PUBLIC cxx_std_17)
set_target_properties(starlet_ai_model PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(starlet_ai_model PUBLIC starlet::host)

if(NOT TARGET starlet::os)
    return()
endif()
add_library(starlet_ai STATIC
    ai.cpp
    ai_sdk.cpp
    platform_starlet.cpp
)
add_library(starlet::ai ALIAS starlet_ai)
target_include_directories(starlet_ai PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(starlet_ai PUBLIC cxx_std_17)
set_target_properties(starlet_ai PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(starlet_ai PUBLIC starlet::os starlet::host)
