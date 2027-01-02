# Rive's native ABI is intentionally private to this process. Lua, the shell
# and the authoring tools never load the SDK DLL into their address space.
set(_rive "${CMAKE_SOURCE_DIR}/third_party/rive")
file(SHA256 "${_rive}/rive_native.dll" _rive_dll)
file(SHA256 "${_rive}/rive_native.lib" _rive_lib)
if(NOT _rive_dll STREQUAL "ebdf8c637467bd51a6cec3345750cb48c2d6f66d9462b37a027a455fc78bfde1"
   OR NOT _rive_lib STREQUAL "0fce07acc7e6aecc748afd516961fa1869160ff8c002391225a1dcdee81ed9f8")
    message(FATAL_ERROR "Unexpected rive_native binaries. Check the Windows 0.1.11+3 release.")
endif()

add_executable(SnowDesktopRive
    src/resources/app_icon.rc
    src/widget/runtime/widget_rive_worker.cpp
    src/widget/runtime/widget_rive_protocol.h
    src/widget/runtime/widget_rive_native.h
    src/widget/view/widget_rive_renderer.cpp
    src/widget/view/widget_rive_images.cpp
    src/widget/view/widget_rive_images.h
    src/widget/view/widget_rive_renderer.h
    src/widget/packages/widget_rive_format.h)
snowdesktop_add_executable_version_resource(SnowDesktopRive "SnowDesktop Rive animation worker")
snowdesktop_private_runtime_target(SnowDesktopRive "${CMAKE_BINARY_DIR}/$<CONFIG>")
target_compile_features(SnowDesktopRive PRIVATE cxx_std_20)
target_compile_definitions(SnowDesktopRive PRIVATE _UNICODE UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(SnowDesktopRive PRIVATE src)
target_link_libraries(SnowDesktopRive PRIVATE "${_rive}/rive_native.lib" advapi32 d2d1 windowscodecs ole32)
if(MSVC)
    set_property(TARGET SnowDesktopRive PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(SnowDesktopRive PRIVATE /W4 /permissive- /EHsc /utf-8)
endif()
# The upstream DLL uses the release VC14 CRT even in a Debug host. Resolve the
# redistributable files from the selected VS toolchain, never from System32.
string(REGEX REPLACE ",.*$" "" _rive_vs "${CMAKE_GENERATOR_INSTANCE}")
file(GLOB _rive_crts LIST_DIRECTORIES true
    "${_rive_vs}/VC/Redist/MSVC/14.*/x64/Microsoft.VC14*.CRT"
    "$ENV{VCToolsRedistDir}/x64/Microsoft.VC14*.CRT")
list(SORT _rive_crts COMPARE NATURAL ORDER DESCENDING)
foreach(_crt IN LISTS _rive_crts)
    if(EXISTS "${_crt}/msvcp140.dll" AND EXISTS "${_crt}/vcruntime140.dll"
       AND EXISTS "${_crt}/vcruntime140_1.dll")
        set(_rive_redist "${_crt}")
        break()
    endif()
endforeach()
if(NOT _rive_redist)
    message(FATAL_ERROR "The x64 Visual C++ 14 redistributable files are required by Rive Native.")
endif()
set(_rive_files "${_rive}/rive_native.dll" "${_rive_redist}/msvcp140.dll"
    "${_rive_redist}/vcruntime140.dll" "${_rive_redist}/vcruntime140_1.dll")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_rive_files} "${_rive}/rive_native.lib")
add_custom_command(TARGET SnowDesktopRive POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${_rive_files} "$<TARGET_FILE_DIR:SnowDesktopRive>"
    VERBATIM)
add_dependencies(SnowDesktop SnowDesktopRive)
