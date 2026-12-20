# The DSP microcode models' mailbox protocols, and a synthetic workload against the
# pre-move model's result.
add_executable(starlet_dsp_tests jaudio_tests.cpp)
target_link_libraries(starlet_dsp_tests PRIVATE starlet::dsp)
add_test(NAME starlet_dsp COMMAND starlet_dsp_tests)
set_tests_properties(starlet_dsp PROPERTIES TIMEOUT 60)

add_executable(starlet_dsp_ax_tests ax_tests.cpp)
target_link_libraries(starlet_dsp_ax_tests PRIVATE starlet::dsp)
add_test(NAME starlet_dsp_ax COMMAND starlet_dsp_ax_tests)
set_tests_properties(starlet_dsp_ax PROPERTIES TIMEOUT 60)
