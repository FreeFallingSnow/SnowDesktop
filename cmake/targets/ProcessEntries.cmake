# The WinUI project owns the core, XAML and common assets. Each small GUI
# image supplies a distinct version resource and enters the same in-process ABI.
function(snowdesktop_process_entry role switch)
    set(target "SnowDesktopEntry${role}")
    add_executable(${target} WIN32 src/platform/process_entry.cpp src/resources/app_icon.rc)
    snowdesktop_enable_native_window_compatibility(${target})
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        PDB_NAME "${target}")
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(${target} PRIVATE shell32)
    target_link_options(${target} PRIVATE
        "/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'")
    if(role STREQUAL "Desktop")
        # Only the application may carry the self-contained Windows App SDK.
        # Finish the shared XAML module before collecting its deployment files.
        snowdesktop_configure_winui(${target})
        set_target_properties(${target} PROPERTIES
            OUTPUT_NAME SnowDesktop
            VS_GLOBAL_SnowDesktopDeployEntry "true"
            # Leave SnowDesktop.pri to the DLL. Merge it and the SDK maps
            # into the default index used by every executable in this folder.
            VS_GLOBAL_ProjectPriFileName "resources.pri"
            VS_GLOBAL_GeneratedFilesDir "generated\\desktop-entry\\$(Configuration)\\")
        add_dependencies(${target} SnowDesktop)
        target_sources(${target} PRIVATE
            "${SNOWDESKTOP_EXE_VERSION_RESOURCE}"
            "${CMAKE_SOURCE_DIR}/cmake/desktop_heap.manifest")
    else()
        set_target_properties(${target} PROPERTIES OUTPUT_NAME "SnowDesktop.${role}")
        target_compile_definitions(${target} PRIVATE "SNOWDESKTOP_ROLE_SWITCH=L\"${switch}\"")
        if(role STREQUAL "WidgetInstall")
            target_compile_definitions(${target} PRIVATE SNOWDESKTOP_INSTALL_CHECK)
        endif()
        snowdesktop_add_executable_version_resource(${target} "SnowDesktop ${role}")
        set_property(GLOBAL APPEND PROPERTY SNOWDESKTOP_ROLE_FILES "SnowDesktop.${role}.exe")
        add_dependencies(SnowDesktop ${target})
    endif()
endfunction()

snowdesktop_process_entry(Desktop "")
snowdesktop_process_entry(Settings "--settings-ui")
snowdesktop_process_entry(Recovery "--watch-process-handle=")
snowdesktop_process_entry(ShellMenu "--shell-menu-helper")
snowdesktop_process_entry(ShellOpen "--shell-open-helper")
snowdesktop_process_entry(StartMenu "--start-menu-helper")
snowdesktop_process_entry(GameGuard "--extreme-game-mode-guard")
snowdesktop_process_entry(IconRestore "--restore-explorer-icons")
snowdesktop_process_entry(Startup "--snowdesktop-startup-elevated=")
snowdesktop_process_entry(PackagedStartup "--snowdesktop-packaged-startup-operation=")
snowdesktop_process_entry(Symbols "--internal-taskbar-symbols")
snowdesktop_process_entry(WidgetPreview "--widget-author-preview")
snowdesktop_process_entry(WidgetInstall "--widget-author-preview")
snowdesktop_process_entry(NativePreview "--native-component-preview")
snowdesktop_process_entry(SettingsPreview "--settings-visual-preview")
snowdesktop_process_entry(AnimationTest "--animation-test")

get_property(role_files GLOBAL PROPERTY SNOWDESKTOP_ROLE_FILES)
string(JOIN "\n" role_inventory ${role_files})
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/process-images.txt" CONTENT "@role_inventory@\n" @ONLY)
