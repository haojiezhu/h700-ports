find_package(Threads REQUIRED)
add_library(galaxy_split_worker STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../src/platform/split_worker.cpp")
target_link_libraries(galaxy_split_worker PUBLIC petari_headers Threads::Threads petari_native_heap)
target_include_directories(galaxy_split_worker PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../src")
