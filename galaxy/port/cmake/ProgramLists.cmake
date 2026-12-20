# Host tool that merges program lists recorded on devices into the shipped list.
add_executable(galaxy_merge_program_lists
    "${CMAKE_CURRENT_LIST_DIR}/../tools/program-lists/merge_program_lists.cpp"
    # Only the GLES library carries the list reader, and it needs no GL itself.
    "${GALAXY_STARLET_DIR}/src/gx/gles/program_list.cpp")
target_link_libraries(galaxy_merge_program_lists PRIVATE starlet::gx)

# A source tree without the package has no list to test with.
set(GALAXY_PROGRAM_LIST "${CMAKE_CURRENT_LIST_DIR}/../packaging/ports/smg/smg/programs.list")
if(BUILD_TESTING AND EXISTS "${GALAXY_PROGRAM_LIST}")
    add_test(NAME galaxy_merge_program_lists
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tests/packaging/test_merge_program_lists.py"
        "$<TARGET_FILE:galaxy_merge_program_lists>" "${GALAXY_PROGRAM_LIST}")
endif()
