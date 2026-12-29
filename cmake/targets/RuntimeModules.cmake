# Production modules shared by the host, authoring tool and native tests.
# Keep Windows/XAML composition roots on their executable targets; these
# modules declare their own inputs and do not consume executable XAML headers.
function(snowdesktop_add_runtime_module target)
    cmake_parse_arguments(MODULE "" "" "SOURCES;LINK_LIBRARIES" ${ARGN})
    add_library(${target} STATIC ${MODULE_SOURCES})
    target_compile_features(${target} PUBLIC cxx_std_20)
    target_include_directories(${target} PUBLIC "${CMAKE_SOURCE_DIR}/src")
    if(MODULE_LINK_LIBRARIES)
        target_link_libraries(${target} PUBLIC ${MODULE_LINK_LIBRARIES})
    endif()
    if(MSVC)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY
            "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        # Preserve the host's Release crash/debug symbols in the shared objects.
        # Debug keeps CMake's own information format without overriding /Zi.
        target_compile_options(${target} PRIVATE /W4 /permissive- /EHsc /utf-8
            $<$<CONFIG:Release>:/Z7>)
        target_compile_definitions(${target} PRIVATE
            _UNICODE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -pedantic)
    endif()
    set_property(GLOBAL APPEND PROPERTY SNOWDESKTOP_RUNTIME_MODULES ${target})
endfunction()

snowdesktop_add_runtime_module(SnowDesktopRuntimePolicy
    SOURCES src/platform/runtime_module_policy.cpp)

snowdesktop_add_runtime_module(SnowDesktopAtomicFile
    SOURCES src/data/atomic_file.cpp)
snowdesktop_add_runtime_module(SnowDesktopUtf8
    SOURCES src/common/utf8.cpp)
snowdesktop_add_runtime_module(SnowDesktopJson
    SOURCES src/common/json_value.cpp)
snowdesktop_add_runtime_module(SnowDesktopClipboardText
    SOURCES src/drag_drop/clipboard_text_file.cpp
        third_party/html2md/src/html2md.cpp
        third_party/html2md/src/table.cpp
    LINK_LIBRARIES SnowDesktopJson)
target_include_directories(SnowDesktopClipboardText PRIVATE "${CMAKE_SOURCE_DIR}/third_party/html2md/include")
snowdesktop_add_runtime_module(SnowDesktopWidgetPermissions
    SOURCES src/widget/permissions/widget_permission_broker.cpp
        src/widget/permissions/widget_permission_state.cpp
    LINK_LIBRARIES bcrypt)
snowdesktop_add_runtime_module(SnowDesktopWidgetLuaRuntime
    SOURCES src/widget/runtime/lua_runtime.cpp
        src/widget/runtime/widget_lua_lifecycle.cpp
    LINK_LIBRARIES SnowDesktopLua SnowDesktopPerfetto)
snowdesktop_add_runtime_module(SnowDesktopWidgetPackages
    SOURCES src/widget/packages/widget_package.cpp
        src/widget/packages/widget_package_archive.cpp
        src/widget/packages/widget_package_catalog.cpp
        src/widget/packages/widget_package_development.cpp
        src/widget/packages/widget_package_install.cpp
        src/widget/packages/widget_package_lifecycle.cpp
        src/widget/packages/widget_package_maintenance.h
        src/widget/packages/widget_package_manifest_fields.cpp
        src/widget/packages/widget_package_permissions.cpp
        src/widget/packages/widget_package_read.cpp
        src/widget/packages/widget_package_registry.cpp
        src/widget/packages/widget_package_sources.cpp
        src/widget/packages/widget_package_validation.cpp
        src/widget/packages/widget_local_catalog_publisher.cpp
        src/widget/packages/widget_size_rules.cpp
        src/widget/runtime/widget_logical_slot.cpp
    LINK_LIBRARIES SnowDesktopAtomicFile SnowDesktopJson SnowDesktopWidgetPermissions bcrypt ole32)

# A retained local folder need not be part of this build. Identify shipped
# packages by UUID so renaming a directory does not retire a widget.
file(GLOB snowdesktop_builtin_manifests CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/widgets/*/widget.json")
set(snowdesktop_builtin_ids "")
foreach(manifest IN LISTS snowdesktop_builtin_manifests)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    file(READ "${manifest}" manifest_json)
    string(JSON builtin_id GET "${manifest_json}" id)
    if(NOT builtin_id MATCHES "^[a-fA-F0-9-]+$")
        message(FATAL_ERROR "Invalid built-in widget ID in ${manifest}")
    endif()
    string(APPEND snowdesktop_builtin_ids "    \"${builtin_id}\",\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_widget_ids.inc"
    CONTENT "@snowdesktop_builtin_ids@" @ONLY)
target_include_directories(SnowDesktopWidgetPackages PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

snowdesktop_add_runtime_module(SnowDesktopWidgetApiRegistry
    SOURCES src/widget/api/widget_api_registry.cpp
    LINK_LIBRARIES SnowDesktopLua)
snowdesktop_add_runtime_module(SnowDesktopWidgetAuthoring
    SOURCES src/widget/authoring/widget_author_permissions.cpp
        src/widget/authoring/widget_author_test.cpp
    LINK_LIBRARIES SnowDesktopWidgetPackages SnowDesktopWidgetLuaRuntime)
snowdesktop_add_runtime_module(SnowDesktopWidgetStorage
    SOURCES src/widget/storage/widget_storage_transaction.cpp
        src/widget/storage/widget_storage_value.cpp
        src/widget/storage/widget_storage_persistence.cpp
        src/widget/storage/widget_secret_store.cpp
    LINK_LIBRARIES SnowDesktopAtomicFile SnowDesktopJson SnowDesktopUtf8 bcrypt crypt32)

# Shared native services used by the host and module-level behavior scenarios.
# Data paths use deployment identity. Deployment actions and diagnostic logging
# consume data paths and retain the higher-level platform dependencies.
snowdesktop_add_runtime_module(SnowDesktopSteamRuntimeIdentity
    SOURCES src/steam/steam_runtime_context.cpp
    LINK_LIBRARIES SnowDesktopJson)
snowdesktop_add_runtime_module(SnowDesktopDataPaths
    SOURCES src/data/data_paths.cpp src/data/portable_data_migration.cpp
        src/diagnostics/debug_profile.cpp src/platform/deployment_identity.cpp
    LINK_LIBRARIES SnowDesktopAtomicFile SnowDesktopJson SnowDesktopSteamRuntimeIdentity shell32 ole32)
snowdesktop_add_runtime_module(SnowDesktopRuntimeEnvironment
    SOURCES src/diagnostics/diagnostic_log.cpp
        src/platform/deployment_context.cpp src/platform/hook_entry_deployment.cpp
    LINK_LIBRARIES SnowDesktopApplicationVersion SnowDesktopDataPaths SnowDesktopAtomicFile SnowDesktopJson
        SnowDesktopSteamRuntimeIdentity SnowDesktopRuntimePolicy
        advapi32 bcrypt ole32 runtimeobject shell32 shlwapi windowsapp)
target_compile_definitions(SnowDesktopRuntimeEnvironment PRIVATE
    SNOWDESKTOP_STORE_ID="${SNOWDESKTOP_STORE_ID}"
    SNOWDESKTOP_PACKAGE_FAMILY_NAME="${SNOWDESKTOP_PACKAGE_FAMILY_NAME}")
# Match the host's C++/WinRT projection package, without WinUI, XAML or its
# generated application types. NuGet restore remains target-local.
set_target_properties(SnowDesktopRuntimeEnvironment PROPERTIES
    VS_PACKAGE_REFERENCES "Microsoft.Windows.CppWinRT_${SNOWDESKTOP_CPPWINRT_PACKAGE_VERSION}")
snowdesktop_add_runtime_module(SnowDesktopThemePolicy
    SOURCES src/theme/personalization_presets.cpp src/theme/panel_gradient.cpp
        src/theme/edge_light_settings.cpp src/theme/edge_light_codec.cpp
        src/theme/surface_theme.cpp)
snowdesktop_add_runtime_module(SnowDesktopSettingsPolicy
    SOURCES src/settings/animation_settings.cpp src/settings/shell_extension_settings.cpp
        src/desktop/desktop_idle_hide_preferences.cpp src/settings/bar_settings_rules.cpp
        src/navigation/navigation_settings_rules.cpp
    LINK_LIBRARIES SnowDesktopRuntimePolicy user32)
snowdesktop_add_runtime_module(SnowDesktopThemeLibrary
    SOURCES src/theme/theme_library.cpp
    LINK_LIBRARIES SnowDesktopJson SnowDesktopThemePolicy SnowDesktopSettingsPolicy ole32)
snowdesktop_add_runtime_module(SnowDesktopAppFonts
    SOURCES src/ui/render/app_font.cpp
    LINK_LIBRARIES dwrite gdi32 ole32)
snowdesktop_add_runtime_module(SnowDesktopNativeUtilities
    SOURCES src/common/utils.cpp src/icons/shell_icon_bitmap.cpp src/icons/shortcut_icon_resource.cpp
        src/desktop/desktop_icon_settings.cpp src/platform/explorer_shell_launch.cpp
    LINK_LIBRARIES SnowDesktopRuntimeEnvironment SnowDesktopSettingsPolicy
        comctl32 d2d1 dwrite gdi32 ole32 shell32 shcore shlwapi user32 windowscodecs xmllite)
snowdesktop_add_runtime_module(SnowDesktopLocalization
    SOURCES src/common/l10n.cpp
    LINK_LIBRARIES SnowDesktopJson)
# Runtime policy implementations stay out of the widely shared settings types.
snowdesktop_add_runtime_module(SnowDesktopDockPolicy
    SOURCES src/dock/dock_fullscreen_policy.cpp src/dock/dock_tray_rules.cpp
        src/dock/dock_layout_settings.cpp src/dock/dock_attention_dot.cpp
        src/dock/dock_settings_rules.cpp src/dock/dock_tray_targets.cpp
        src/dock/floating_dock_rules.cpp src/dock/dock_magnification.cpp
        src/dock/dock_running_animation.cpp src/dock/dock_rename_layout.cpp
        src/dock/dock_window_rules.cpp src/dock/dock_minimize_target_policy.cpp
    LINK_LIBRARIES SnowDesktopFullscreen user32 gdi32)
snowdesktop_add_runtime_module(SnowDesktopFullscreen
    SOURCES src/platform/foreground_fullscreen.cpp
    LINK_LIBRARIES user32 dwmapi)
snowdesktop_add_runtime_module(SnowDesktopSettingsPersistence
    SOURCES src/settings/settings_controller.cpp src/settings/settings_action_result.cpp
        src/settings/settings_route.cpp src/settings/settings_update_rules.cpp
        src/settings/settings_store_native.cpp src/settings/general_settings.cpp
        src/system/status_bar/status_bar_settings.cpp
        src/settings/category_settings.cpp src/dock/dock_settings.cpp
        src/dock/dock_fullscreen_storage.cpp src/dock/dock_tray_storage.cpp
        src/dock/dock_gradient_storage.cpp
        src/navigation/navigation_settings.cpp src/theme/personalization.cpp
        src/theme/personalization_path.cpp
        src/theme/theme_library_settings.cpp
        src/ui/render/native_tooltip_preferences.cpp
    LINK_LIBRARIES SnowDesktopJson SnowDesktopRuntimeEnvironment SnowDesktopNativeUtilities
        SnowDesktopLocalization SnowDesktopPerfetto SnowDesktopDockPolicy
        SnowDesktopSettingsPolicy SnowDesktopThemePolicy SnowDesktopThemeLibrary dwmapi)
snowdesktop_add_runtime_module(SnowDesktopLargeIconConfig
    SOURCES src/icons/large_icon_config_codec.cpp
    LINK_LIBRARIES SnowDesktopThemePolicy)
snowdesktop_add_runtime_module(SnowDesktopLayoutStorage
    SOURCES src/data/layout_storage.cpp src/data/layout_backup_files.cpp
    LINK_LIBRARIES SnowDesktopAtomicFile SnowDesktopDockPolicy SnowDesktopJson SnowDesktopLargeIconConfig)
snowdesktop_add_runtime_module(SnowDesktopWidgetTasks
    SOURCES src/widget/tasks/widget_task_broker.cpp
    LINK_LIBRARIES SnowDesktopPerfetto)
snowdesktop_add_runtime_module(SnowDesktopDockWindowPin
    SOURCES src/dock/dock_window_pin.cpp
    LINK_LIBRARIES SnowDesktopWindowSupport SnowDesktopThemePolicy d2d1 dwmapi)
if(MSVC)
    target_compile_options(SnowDesktopRuntimeEnvironment PRIVATE /bigobj)
    foreach(module IN ITEMS SnowDesktopSteamRuntimeIdentity SnowDesktopDataPaths SnowDesktopRuntimeEnvironment
            SnowDesktopNativeUtilities SnowDesktopLocalization SnowDesktopSettingsPersistence
            SnowDesktopLayoutStorage SnowDesktopWidgetTasks SnowDesktopDockWindowPin
            SnowDesktopDockPolicy SnowDesktopFullscreen SnowDesktopSettingsPolicy SnowDesktopAppFonts
            SnowDesktopRuntimePolicy SnowDesktopThemePolicy SnowDesktopThemeLibrary)
        # These sources previously used the host's Windows 10 platform and CRT
        # compatibility definitions. Keep them explicit on their new owners.
        target_compile_definitions(${module} PRIVATE
            _CRT_SECURE_NO_WARNINGS WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    endforeach()
endif()

# Replace matching production translation units with their owning module.
# Existing source inventories remain the selection input, so adding a consumer
# cannot silently leave a second copy of a promoted source in that target.
function(snowdesktop_use_runtime_modules target)
    get_target_property(sources ${target} SOURCES)
    get_property(modules GLOBAL PROPERTY SNOWDESKTOP_RUNTIME_MODULES)
    foreach(module IN LISTS modules)
        get_target_property(module_sources ${module} SOURCES)
        set(uses_module FALSE)
        foreach(source IN LISTS module_sources)
            if(source IN_LIST sources)
                list(REMOVE_ITEM sources "${source}")
                set(uses_module TRUE)
            endif()
        endforeach()
        if(uses_module)
            target_link_libraries(${target} PRIVATE ${module})
        endif()
    endforeach()
    set_property(TARGET ${target} PROPERTY SOURCES "${sources}")
endfunction()

snowdesktop_use_runtime_modules(SnowDesktop)
snowdesktop_use_runtime_modules(snowwidget)
snowdesktop_use_runtime_modules(SnowDesktopLauncher)

target_link_libraries(SnowDesktop PRIVATE SnowDesktopJson)
target_link_libraries(snowwidget PRIVATE SnowDesktopJson SnowDesktopLocalization)
target_link_libraries(SnowDesktopLauncher PRIVATE SnowDesktopJson)

# These independent owners consume runtime animation/module policy without
# selecting its source inventory, so declare the link edge explicitly.
target_link_libraries(SnowDesktopWindowHelper PRIVATE SnowDesktopSettingsPolicy SnowDesktopThemePolicy)
target_link_libraries(SnowDesktopWindowSupport PUBLIC SnowDesktopRuntimePolicy)
# The independent window helper supplies its own platform service providers;
# retain that build variant instead of linking the host runtime environment.

# Standalone owners also consume the definitions moved out of public headers.
if(TARGET SnowDesktopTaskbarHook)
    target_link_libraries(SnowDesktopTaskbarHook PRIVATE SnowDesktopThemePolicy)
endif()
target_link_libraries(SnowDesktopTextInput PUBLIC SnowDesktopAppFonts)

# Compute helper identity after production dependency edges are complete.
snowdesktop_window_support_build_identity()
