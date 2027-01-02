add_subdirectory(third_party/libical EXCLUDE_FROM_ALL)

add_library(SnowDesktopQrCode STATIC third_party/qrcodegen/qrcodegen.cpp)
target_compile_features(SnowDesktopQrCode PRIVATE cxx_std_20)
set_property(SOURCE src/winui/feishu_calendar_presenter.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/third_party/qrcodegen")
set_property(TARGET SnowDesktopQrCode PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

list(APPEND SNOWDESKTOP_SOURCES
    src/widget/runtime/widget_shared_work.cpp
    src/widget/runtime/widget_shared_work_host.cpp
)

add_library(SnowDesktop SHARED
    ${SNOWDESKTOP_SOURCES}
    src/resources/resource.rc
)
include(cmake/targets/ProcessEntries.cmake)
source_group(TREE "${CMAKE_SOURCE_DIR}/src" PREFIX "Source" FILES
    ${SNOWDESKTOP_SOURCES}
    src/resources/resource.rc)
snowdesktop_enable_native_window_compatibility(SnowDesktop)

function(snowdesktop_configure_host target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_include_directories(${target} PRIVATE
        src
        "${CMAKE_BINARY_DIR}/generated"
        src/core
        src/app
        src/winui
        "${CMAKE_BINARY_DIR}/generated/xaml/$<CONFIG>"
    )

    if (MSVC)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(${target} PRIVATE /MP${SNOWDESKTOP_COMPILE_JOBS} /bigobj /W4 /permissive- /EHsc /utf-8 /Z7)
        target_compile_definitions(${target} PRIVATE
            _UNICODE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
            WINVER=0x0A00 _WIN32_WINNT=0x0A00
            DISABLE_XAML_GENERATED_MAIN
            SNOWDESKTOP_STEAM_APP_ID=${SNOWDESKTOP_STEAM_APP_ID}
            SNOWDESKTOP_STORE_ID="${SNOWDESKTOP_STORE_ID}"
            SNOWDESKTOP_PACKAGE_FAMILY_NAME="${SNOWDESKTOP_PACKAGE_FAMILY_NAME}")
        target_precompile_headers(${target} PRIVATE
            <windows.h>
            <shlwapi.h>
            <shlobj.h>
            <shellapi.h>
            <d2d1_1.h>
            <wrl/client.h>
            <algorithm>
            <atomic>
            <cmath>
            <cstdint>
            <fstream>
            <functional>
            <memory>
            <mutex>
            <sstream>
            <string>
            <thread>
            <unordered_map>
            <unordered_set>
            <vector>
        )
        target_link_options(${target} PRIVATE
            "/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'"
            /DELAYLOAD:Microsoft.UI.Windowing.Core.dll
            /DEBUG:FULL /INCREMENTAL:NO /OPT:REF /OPT:ICF)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -pedantic)
        target_compile_definitions(${target} PRIVATE
            _UNICODE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
            SNOWDESKTOP_STEAM_APP_ID=${SNOWDESKTOP_STEAM_APP_ID}
            SNOWDESKTOP_STORE_ID="${SNOWDESKTOP_STORE_ID}"
            SNOWDESKTOP_PACKAGE_FAMILY_NAME="${SNOWDESKTOP_PACKAGE_FAMILY_NAME}")
    endif()

    target_link_libraries(${target} PRIVATE
        SnowDesktopApplicationVersion webpdecoder SnowDesktopPuff SnowDesktopWindowSupport SnowDesktopLibIcal SnowDesktopQrCode
        ${SNOWDESKTOP_SYSTEM_CONTROL_LIBRARIES}
        SnowDesktopLua SnowDesktopEverything SnowDesktopPinyinData
        SnowDesktopSearchVisibility
        comctl32 d2d1 d3d11 dbghelp dcomp dwmapi dwrite dxgi dxguid gdi32 msimg32
        advapi32 bcrypt crypt32 delayimp hid imm32 iphlpapi mfuuid ole32 oleacc oleaut32 pdh propsys runtimeobject shcore shell32 shlwapi uiautomationcore urlmon user32 userenv windowsapp windowscodecs uuid winhttp ws2_32 xmllite
        version wbemuuid taskschd wtsapi32
    )

    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/widgets"
            "$<TARGET_FILE_DIR:SnowDesktop>/widgets"
        COMMENT "Copying widget scripts to output (SnowDesktop)..."
    )
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/lang"
            "$<TARGET_FILE_DIR:SnowDesktop>/lang"
        COMMENT "Copying language files to output (SnowDesktop)..."
    )
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SnowDesktop>/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/libwebp/COPYING" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/libwebp-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/libwebp/PATENTS" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/libwebp-PATENTS.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/libical/LICENSE.txt" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/libical-NOTICE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/rive/LICENSE" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/RiveNative-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/rive/runtime-LICENSE" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/RiveRuntime-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/libical/LICENSES/MPL-2.0.txt" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/libical-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/qrcodegen/LICENSE.txt" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/qrcodegen-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/puff/puff.h" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/puff-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/intel-dptf/LICENSE.txt" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/Intel-DPTF-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/html2md/COPYING" "$<TARGET_FILE_DIR:SnowDesktop>/licenses/html2md-LICENSE.txt")
endfunction()

# Isolate CLR and vendor sensor failures from the desktop process.
find_program(THERMAL_DOTNET dotnet REQUIRED)
file(READ "${CMAKE_SOURCE_DIR}/version.json" thermal_version_json)
string(JSON thermal_version GET "${thermal_version_json}" version)
set(thermal_src "${CMAKE_SOURCE_DIR}/src/system/thermal")
set(thermal_rc "${SNOWDESKTOP_VERSION_RESOURCE_DIR}/SnowDesktop.Thermal.version.rc")
set(SNOWDESKTOP_ORIGINAL_FILENAME "SnowDesktop.Thermal.exe")
set(SNOWDESKTOP_FILE_TYPE VFT_APP)
set(SNOWDESKTOP_LEGAL_COPYRIGHT "Copyright (c) SnowDesktop contributors")
snowdesktop_write_process_version("${thermal_rc}")
# The managed compiler accepts a single Win32 resource bundle. Compile the
# same icon groups as the native host alongside all localized version blocks.
set(thermal_bundle "${SNOWDESKTOP_VERSION_RESOURCE_DIR}/SnowDesktop.Thermal.rc")
file(CONFIGURE OUTPUT "${thermal_bundle}" CONTENT [=[
#include "app_icon.rc"
// RC only honors code_page in the top-level resource file.
#pragma code_page(65001)
#include "SnowDesktop.Thermal.version.rc"
]=] @ONLY)
set(thermal_res "${CMAKE_BINARY_DIR}/thermal-obj/$<CONFIG>/SnowDesktop.Thermal.res")
set(thermal_out "${CMAKE_BINARY_DIR}/$<CONFIG>/thermal")
add_custom_command(OUTPUT "${thermal_out}/SnowDesktop.Thermal.exe"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/thermal-obj/$<CONFIG>"
    COMMAND "${CMAKE_RC_COMPILER}" /nologo "/fo${thermal_res}"
        /I "${CMAKE_SOURCE_DIR}/src" /I "${CMAKE_SOURCE_DIR}/src/resources"
        /I "${SNOWDESKTOP_VERSION_RESOURCE_DIR}" "${thermal_bundle}"
    COMMAND "${THERMAL_DOTNET}" build "${thermal_src}/SnowDesktop.Thermal.csproj"
        -c "$<CONFIG>" -o "${thermal_out}" "-p:Version=${thermal_version}"
        "-p:Win32Resource=${thermal_res}"
        "-p:BaseIntermediateOutputPath=${CMAKE_BINARY_DIR}/thermal-obj/$<CONFIG>/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/third_party/librehardwaremonitor/LICENSE" "${thermal_out}/LICENSE"
    DEPENDS "${thermal_bundle}" "${thermal_rc}"
        "${CMAKE_SOURCE_DIR}/src/resources/app_icon.rc" "${CMAKE_SOURCE_DIR}/src/resources/resource.h"
        "${CMAKE_SOURCE_DIR}/assets/icon/icon.ico" "${CMAKE_SOURCE_DIR}/assets/icon/icon_small.ico"
        "${thermal_src}/SnowDesktop.Thermal.csproj" "${thermal_src}/Monitor.cs" "${thermal_src}/Authorization.cs"
        "${CMAKE_SOURCE_DIR}/version.json" "${CMAKE_SOURCE_DIR}/third_party/librehardwaremonitor/LICENSE"
    VERBATIM)
add_custom_target(SnowDesktopThermal DEPENDS "${thermal_out}/SnowDesktop.Thermal.exe")
add_dependencies(SnowDesktop SnowDesktopThermal)
