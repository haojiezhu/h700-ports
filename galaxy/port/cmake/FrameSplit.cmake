add_library(galaxy_frame_split STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/game/frame_split.cpp")
target_link_libraries(galaxy_frame_split PUBLIC petari_headers galaxy_split_worker galaxy_native_gx_sdk petari_native_shape_commands petari_native_math petari_native_video)
target_include_directories(galaxy_frame_split PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src")
target_compile_options(galaxy_frame_split PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
