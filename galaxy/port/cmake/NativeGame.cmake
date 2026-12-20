set(petari_native_game_sources ${PETARI_GAME_SOURCES} ${PETARI_ENGINE_SOURCES} ${PETARI_NW4R_SOURCES})
list(REMOVE_ITEM petari_native_game_sources
    "${PETARI_SOURCE_DIR}/src/Game/System/FileRipper.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/NWC24/NWC24System.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/NWC24/NWC24SendThread.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/HomeButtonMenuWrapper.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/System/GameSystemException.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JUtility/JUTException.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Speaker/SpkTable.cpp"
    "${PETARI_SOURCE_DIR}/src/Game/Speaker/SpkWave.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRMemArchive.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRAramArchive.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRDvdArchive.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JKernel/JKRCompArchive.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASWSParser.cpp"
    "${PETARI_SOURCE_DIR}/src/JSystem/JAudio2/JASBNKParser.cpp")
get_property(petari_native_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(petari_native_runtime_targets)
foreach(target IN LISTS petari_native_targets)
    get_target_property(kind "${target}" TYPE)
    if(kind STREQUAL "STATIC_LIBRARY" AND NOT target MATCHES "(_test|_tests)$")
        get_target_property(sources "${target}" SOURCES)
        set(is_test_fixture FALSE)
        foreach(source IN LISTS sources)
            if(source MATCHES "/tests/")
                set(is_test_fixture TRUE)
            endif()
        endforeach()
        if(is_test_fixture)
            continue()
        endif()
        list(APPEND petari_native_runtime_targets "${target}")
        list(REMOVE_ITEM petari_native_game_sources ${sources})
    endif()
endforeach()
list(REMOVE_DUPLICATES petari_native_game_sources)

# These compile targets retain unresolved platform services for the executable.
# Game logic advances every retrace; frames draw at most every GALAXY_RENDER_INTERVAL-th retrace.
set(GALAXY_RENDER_INTERVAL 1 CACHE STRING "Minimum retraces per rendered frame (1 or 2)")
if(NOT GALAXY_RENDER_INTERVAL MATCHES "^[12]$")
    message(FATAL_ERROR "GALAXY_RENDER_INTERVAL must be 1 or 2")
endif()
set_property(SOURCE "${PETARI_SOURCE_DIR}/src/Game/System/MainLoopFramework.cpp" APPEND PROPERTY
    COMPILE_DEFINITIONS GALAXY_RENDER_INTERVAL=${GALAXY_RENDER_INTERVAL})
add_library(petari_native_game_objects OBJECT EXCLUDE_FROM_ALL ${petari_native_game_sources})
target_link_libraries(petari_native_game_objects PUBLIC petari_headers ${petari_native_runtime_targets})
target_compile_options(petari_native_game_objects PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)

set(petari_first_boot_sources)
foreach(source IN LISTS petari_native_game_sources)
    if(source MATCHES "/Game/System/(GameSystem[^/]*|GameSequence[^/]*|MainLoopFramework|DrawSyncManager|HeapMemoryWatcher|ResourceHolderManager)\\.cpp$"
       OR source MATCHES "/Game/Scene/LogoScene\\.cpp$"
       OR source MATCHES "/Game/Screen/(TitleSequenceProduct|LogoFader|LayoutActor|LayoutManager|LayoutAnmPlayer|SimpleLayout)\\.cpp$")
        list(APPEND petari_first_boot_sources "${source}")
    endif()
endforeach()
add_library(petari_native_first_boot_objects OBJECT EXCLUDE_FROM_ALL ${petari_first_boot_sources})
target_link_libraries(petari_native_first_boot_objects PUBLIC petari_headers ${petari_native_runtime_targets})
target_compile_options(petari_native_first_boot_objects PRIVATE -ffunction-sections -fdata-sections -ffp-contract=off)
