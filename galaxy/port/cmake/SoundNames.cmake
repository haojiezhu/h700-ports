add_library(petari_native_sound_names STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_sound_names.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_sound_table.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_sequence_collection.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAUSeqCollection.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/game/native_sound_name_index.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JAUSoundTable.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/AudioLib/AudSoundNameConverter.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JGadget/hashcode.cpp")
target_link_libraries(petari_native_sound_names PUBLIC petari_native_audio_archive)
target_compile_options(petari_native_sound_names PRIVATE -ffunction-sections -fdata-sections)
if(BUILD_TESTING)
    add_executable(petari_sound_names_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/sound_name_tests.cpp")
    target_link_libraries(petari_sound_names_test PRIVATE petari_native_sound_names petari_scoped_new)
    if(APPLE)
        target_link_options(petari_sound_names_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_sound_names_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_sound_names COMMAND petari_sound_names_test)
    set_tests_properties(petari_sound_names PROPERTIES TIMEOUT 15)
endif()
if(BUILD_TESTING)
    add_executable(petari_sound_table_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/sound_table_tests.cpp")
    target_link_libraries(petari_sound_table_test PRIVATE petari_native_sound_names petari_scoped_new)
    if(APPLE)
        target_link_options(petari_sound_table_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_sound_table_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_sound_table COMMAND petari_sound_table_test)
    set_tests_properties(petari_sound_table PROPERTIES TIMEOUT 15)
endif()

if(BUILD_TESTING)
    add_executable(petari_sequence_collection_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/sequence_collection_tests.cpp")
    target_link_libraries(petari_sequence_collection_test PRIVATE petari_native_sound_names petari_scoped_new)
    if(APPLE)
        target_link_options(petari_sequence_collection_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_sequence_collection_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_sequence_collection COMMAND petari_sequence_collection_test)
    set_tests_properties(petari_sequence_collection PROPERTIES TIMEOUT 15)
endif()

if(BUILD_TESTING)
    add_executable(petari_track_list_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/track_list_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/JSystem/JGadget/linklist.cpp")
    target_link_libraries(petari_track_list_test PRIVATE petari_headers)
    add_test(NAME petari_track_list COMMAND petari_track_list_test)
    set_tests_properties(petari_track_list PROPERTIES TIMEOUT 15)
endif()
