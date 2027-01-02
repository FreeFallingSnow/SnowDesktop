# The Steam bridge is a separate MIT-licensed executable. It deliberately does
# not link SnowDesktop or any other GPL target from this build. Configure it
# after snowwidget so its Agent Skill bundle can embed the CLI.
include(cmake/targets/Rive.cmake)
add_subdirectory(steam_bridge)
target_link_libraries(SnowDesktop PRIVATE
    SnowDesktopWorkshopManagerSupport)

add_dependencies(SnowDesktop snowwidget SnowDesktopSteamBridge)
snowdesktop_add_product_build(SnowDesktopReleaseBuild SnowDesktopEntryDesktop SnowDesktopLauncher
    SnowDesktopSteamBridge SnowDesktopWorkshopManager snowwidget)
snowdesktop_add_product_build(SnowDesktopDebugBuild SnowDesktopEntryDesktop
    SnowDesktopSteamBridge SnowDesktopWorkshopManager)
# Incremental output directories can retain renamed guides. Use the source
# inventory for installation and add tools from the same rules that stage them.
set(widget_skill_root "${CMAKE_SOURCE_DIR}/widgets/snowdesktop-lua-widget")
file(GLOB_RECURSE widget_skill_files RELATIVE "${widget_skill_root}" CONFIGURE_DEPENDS
    "${widget_skill_root}/*")
list(FILTER widget_skill_files EXCLUDE REGEX "^(editions|bin)/")

set(widget_skill_bin "$<TARGET_FILE_DIR:SnowDesktop>/widgets/snowdesktop-lua-widget/bin")
add_custom_command(TARGET SnowDesktop POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${widget_skill_bin}"
    COMMENT "Embedding component authoring and Workshop tools in the Agent Skill...")
function(snowdesktop_embed_widget_tool source name)
    add_custom_command(TARGET SnowDesktop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${source}" "${widget_skill_bin}/${name}"
        VERBATIM)
    list(APPEND widget_skill_files "bin/${name}")
    set(widget_skill_files "${widget_skill_files}" PARENT_SCOPE)
endfunction()
snowdesktop_embed_widget_tool("$<TARGET_FILE:snowwidget>" snowwidget.exe)
snowdesktop_embed_widget_tool("$<TARGET_FILE:SnowDesktopSteamBridge>" SnowDesktopSteamBridge.exe)
snowdesktop_embed_widget_tool("${CMAKE_SOURCE_DIR}/steam_bridge/LICENSE" SnowDesktopSteamBridge-LICENSE.txt)
snowdesktop_embed_widget_tool("${CMAKE_SOURCE_DIR}/steam_bridge/THIRD_PARTY_NOTICES.md"
    SnowDesktopSteamBridge-THIRD-PARTY-NOTICES.md)
if (SNOWDESKTOP_STEAMWORKS_SDK_ROOT)
    snowdesktop_embed_widget_tool("$<TARGET_FILE_DIR:SnowDesktopSteamBridge>/steam_api64.dll" steam_api64.dll)
endif()

set(widget_skill_inventory "")
foreach(path IN LISTS widget_skill_files)
    string(APPEND widget_skill_inventory "    L\"${path}\",\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/widget_skill_files.inc"
    CONTENT "@widget_skill_inventory@" @ONLY)
target_include_directories(SnowDesktopWorkshopManagerSupport PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
