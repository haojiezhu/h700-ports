add_executable(starlet_ax_diagnostics_tests
    diagnostics_tests.cpp
    "${PROJECT_SOURCE_DIR}/src/ax/diagnostics.cpp"
)
target_include_directories(starlet_ax_diagnostics_tests PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_compile_features(starlet_ax_diagnostics_tests PRIVATE cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(starlet_ax_diagnostics_tests PRIVATE Threads::Threads)
add_test(NAME starlet_ax_diagnostics COMMAND starlet_ax_diagnostics_tests)
set_tests_properties(starlet_ax_diagnostics PROPERTIES TIMEOUT 60)
