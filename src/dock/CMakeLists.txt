cmake_minimum_required(VERSION 3.24)
project(SnowDesktopDockMinimize32 LANGUAGES C CXX)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SnowDesktop.DependencyEvidence.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SnowDesktop.VersionResources.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/SnowDesktop.ProductBuild.cmake")
if (NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Dock minimize helper requires MSVC and -A Win32")
endif()
if (NOT DEFINED SNOWDESKTOP_OUTPUT_DIR)
    message(FATAL_ERROR "SNOWDESKTOP_OUTPUT_DIR must be provided by the host build")
endif()
set(MINHOOK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/minhook")
set(MINHOOK32_SOURCES
    "${MINHOOK_ROOT}/src/buffer.c"
    "${MINHOOK_ROOT}/src/hook.c"
    "${MINHOOK_ROOT}/src/trampoline.c"
    "${MINHOOK_ROOT}/src/hde/hde32.c")
add_library(SnowDesktopDockMinimizeHook32 SHARED dock_minimize_hook.cpp dock_cloak_reconcile.cpp
    ../taskbar_hook/tray_appbar_position.cpp
    ../taskbar_hook/tray_menu_first_show.cpp
    ${MINHOOK32_SOURCES})
target_compile_definitions(SnowDesktopDockMinimizeHook32 PRIVATE SNOWDESKTOP_DOCK_CLOAK_OBSERVER)
target_include_directories(SnowDesktopDockMinimizeHook32 PRIVATE "${MINHOOK_ROOT}/include")
set_source_files_properties(${MINHOOK32_SOURCES} PROPERTIES
    COMPILE_OPTIONS "/wd4100;/wd4201;/wd4244;/wd4267;/wd4310;/wd4701")
add_library(SnowDesktopHookEntry32 SHARED ../taskbar_hook/hook_entry.cpp)
add_executable(SnowDesktopDockMinimizeHost32 WIN32
    ../resources/app_icon.rc
    dock_minimize_hook_host.cpp dock_cloak_dispatcher.cpp
    dock_minimize_target_policy.cpp ../platform/foreground_fullscreen.cpp
    ../platform/runtime_module_policy.cpp)
set_source_files_properties(../resources/app_icon.rc PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/..;${CMAKE_CURRENT_SOURCE_DIR}/../resources")
snowdesktop_add_executable_version_resource(SnowDesktopDockMinimizeHost32
    "SnowDesktop 32-bit Dock minimize animation host")
target_link_libraries(SnowDesktopDockMinimizeHost32 PRIVATE dwmapi shell32 user32)
target_link_libraries(SnowDesktopDockMinimizeHook32 PRIVATE user32 dwmapi comctl32 shell32)
target_link_libraries(SnowDesktopHookEntry32 PRIVATE user32)
foreach(target SnowDesktopDockMinimizeHook32 SnowDesktopDockMinimizeHost32 SnowDesktopHookEntry32)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE /W4 "$<$<COMPILE_LANGUAGE:CXX>:/permissive-;/EHsc>" /utf-8)
    set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    snowdesktop_private_runtime_target(${target} "${SNOWDESKTOP_OUTPUT_DIR}")
endforeach()
if (SNOWDESKTOP_BUILD_HOOK_FIXTURE)
    foreach(marker 1 2)
        add_library(SnowDesktopHookEntryFixture32_${marker} SHARED "../../tests/platform/hook_entry_fixture.cpp")
        target_compile_features(SnowDesktopHookEntryFixture32_${marker} PRIVATE cxx_std_20)
        target_compile_definitions(SnowDesktopHookEntryFixture32_${marker} PRIVATE HOOK_ENTRY_FIXTURE_MARKER=${marker} UNICODE _UNICODE)
        target_compile_options(SnowDesktopHookEntryFixture32_${marker} PRIVATE /W4 /EHsc /utf-8)
        target_link_libraries(SnowDesktopHookEntryFixture32_${marker} PRIVATE user32)
        set_property(TARGET SnowDesktopHookEntryFixture32_${marker} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        set_target_properties(SnowDesktopHookEntryFixture32_${marker} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${SNOWDESKTOP_OUTPUT_DIR}/tests"
            RUNTIME_OUTPUT_DIRECTORY_RELEASE "${SNOWDESKTOP_OUTPUT_DIR}/tests"
            RUNTIME_OUTPUT_DIRECTORY_DEBUG "${SNOWDESKTOP_OUTPUT_DIR}/tests")
    endforeach()
    add_executable(SnowDesktopHookEntryTests32 "../../tests/platform/hook_entry_tests.cpp" "../platform/hook_entry_deployment.cpp")
    target_compile_features(SnowDesktopHookEntryTests32 PRIVATE cxx_std_20)
    target_compile_definitions(SnowDesktopHookEntryTests32 PRIVATE UNICODE _UNICODE NOMINMAX)
    target_include_directories(SnowDesktopHookEntryTests32 PRIVATE "..")
    target_compile_options(SnowDesktopHookEntryTests32 PRIVATE /W4 /EHsc /utf-8)
    target_link_libraries(SnowDesktopHookEntryTests32 PRIVATE user32 bcrypt)
    set_property(TARGET SnowDesktopHookEntryTests32 PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set_target_properties(SnowDesktopHookEntryTests32 PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${SNOWDESKTOP_OUTPUT_DIR}/tests"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${SNOWDESKTOP_OUTPUT_DIR}/tests"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${SNOWDESKTOP_OUTPUT_DIR}/tests")
endif()
