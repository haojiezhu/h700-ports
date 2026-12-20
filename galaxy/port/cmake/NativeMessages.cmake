add_library(petari_native_messages STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/bmg.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/message_tags.cpp")
target_link_libraries(petari_native_messages PUBLIC petari_native_text galaxy_assets)
target_compile_features(petari_native_messages PUBLIC cxx_std_17)

if(BUILD_TESTING)
    add_executable(petari_native_messages_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_messages_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_messages_ui_fixture.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/MessageHolder.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/NPC/TalkMessageInfo.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Screen/MessageTagSkipTagProcessor.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Screen/CustomTagProcessor.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Screen/LayoutCoreUtil.cpp"
        "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_textBox.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Screen/ReplaceTagProcessor.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/StringUtil.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Util/MessageUtil.cpp"
        "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_TagProcessorBase.cpp"
        "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_TextWriterBase.cpp"
        "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_LinkList.cpp")
    target_link_libraries(petari_native_messages_test PRIVATE petari_native_messages petari_native_fonts petari_native_memory)
    target_compile_options(petari_native_messages_test PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
        target_link_options(petari_native_messages_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_messages_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_messages COMMAND petari_native_messages_test)
    set_tests_properties(petari_native_messages PROPERTIES TIMEOUT 30)
endif()
