add_library(petari_native_alarm STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/native_alarm.cpp")
target_link_libraries(petari_native_alarm PUBLIC petari_native_clock)
if(BUILD_TESTING)
    add_executable(petari_native_alarm_test "${CMAKE_CURRENT_LIST_DIR}/../tests/platform/native_alarm_tests.cpp")
    target_link_libraries(petari_native_alarm_test PRIVATE petari_native_alarm)
    add_test(NAME petari_native_alarm COMMAND petari_native_alarm_test)
    set_tests_properties(petari_native_alarm PROPERTIES TIMEOUT 30)
endif()
