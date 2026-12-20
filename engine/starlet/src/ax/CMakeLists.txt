# The audio diagnostics, fed by the host of an AX microcode model (starlet/ax/diagnostics_feed.hpp).
add_library(starlet_ax_diagnostics STATIC diagnostics.cpp)
add_library(starlet::ax_diagnostics ALIAS starlet_ax_diagnostics)
target_include_directories(starlet_ax_diagnostics PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(starlet_ax_diagnostics PUBLIC cxx_std_17)
set_target_properties(starlet_ax_diagnostics PROPERTIES CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)
target_link_libraries(starlet_ax_diagnostics PUBLIC Threads::Threads)
