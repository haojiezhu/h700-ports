add_library(petari_native_layout STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/brlyt.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/brlan.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/assets/tpl.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/compat/native_layout.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_layout.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_animation.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_common.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_pane.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_picture.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_window.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_textBox.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_material.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_group.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_bounding.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_drawInfo.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/lyt/lyt_texMap.cpp"
    "${PETARI_SOURCE_DIR}/src/RVL_SDK/mem/mem_allocator.c"
    "${PETARI_SOURCE_DIR}/src/nw4r/math/math_triangular.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_TextWriterBase.cpp"
    "${PETARI_SOURCE_DIR}/src/nw4r/ut/ut_TagProcessorBase.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/LayoutHolder.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/ResourceInfo.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Util/HashUtil.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Util/StringUtil.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Screen/CustomTagProcessor.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Screen/MessageTagSkipTagProcessor.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Screen/ReplaceTagProcessor.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Screen/LayoutCoreUtil.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Util/MessageUtil.cpp")
target_link_libraries(petari_native_layout PUBLIC petari_native_arc petari_native_messages galaxy_button_prompts petari_native_charwriter petari_native_math petari_native_memory)
target_compile_options(petari_native_layout PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
if(BUILD_TESTING)
    add_executable(petari_native_layout_test "${CMAKE_CURRENT_LIST_DIR}/../tests/abi/native_layout_tests.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/MessageHolder.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/NPC/TalkMessageInfo.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/System/GameSystemFontHolder.cpp")
    target_include_directories(petari_native_layout_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../tests/graphics" "${CMAKE_CURRENT_LIST_DIR}/../tests/abi")
    target_compile_options(petari_native_layout_test PRIVATE -ffunction-sections -fdata-sections)
    target_link_libraries(petari_native_layout_test PRIVATE petari_native_layout petari_scoped_new starlet::gx)
    if(APPLE)
        target_link_options(petari_native_layout_test PRIVATE -Wl,-dead_strip)
    else()
        target_link_options(petari_native_layout_test PRIVATE -Wl,--gc-sections)
    endif()
    add_test(NAME petari_native_layout COMMAND petari_native_layout_test)
    set_tests_properties(petari_native_layout PROPERTIES TIMEOUT 60)
    add_library(petari_native_layout_callers OBJECT
        "${PETARI_SOURCE_DIR}/src/Game/Screen/LayoutManager.cpp"
        "${PETARI_SOURCE_DIR}/src/Game/Screen/IsbnManager.cpp")
    target_link_libraries(petari_native_layout_callers PRIVATE petari_native_layout)
endif()
