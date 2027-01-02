# Build one RT_VERSION resource per Windows language. A single translation
# table under a US-English resource would not let the loader select a locale.
include_guard(GLOBAL)
get_filename_component(_process_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
file(GLOB _process_catalogs CONFIGURE_DEPENDS "${_process_root}/lang/*.json")
set(_langid_en-US 0409)
set(_langid_zh-CN 0804)
set(_langid_zh-TW 0404)
set(_langid_ja-JP 0411)
set(_langid_ko-KR 0412)
set(_langid_es-ES 0C0A)
set(_langid_es-419 580A)
set(_langid_fr-FR 040C)
set(_langid_de-DE 0407)
set(_langid_pl-PL 0415)
set(_langid_pt-BR 0416)
set(_langid_ru-RU 0419)
set(_langid_tr-TR 041F)
foreach(catalog IN LISTS _process_catalogs)
    get_filename_component(locale "${catalog}" NAME_WE)
    if(NOT DEFINED _langid_${locale})
        message(FATAL_ERROR "No Windows LANGID for ${locale}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${catalog}")
    file(READ "${catalog}" catalog_json)
    # Read each translation once for all the executables in this build.
    string(JSON label_SnowDesktop GET "${catalog_json}" "process.desktop")
    string(JSON label_SnowDesktop.Settings GET "${catalog_json}" "process.settings")
    string(JSON label_SnowDesktop.Recovery GET "${catalog_json}" "process.recovery")
    string(JSON label_SnowDesktop.ShellMenu GET "${catalog_json}" "process.contextMenu")
    string(JSON label_SnowDesktop.Thermal GET "${catalog_json}" "process.thermal")
    string(JSON label_SnowDesktopRive GET "${catalog_json}" "process.rive")
    string(JSON label_SnowDesktopWindowHelper GET "${catalog_json}" "process.windowSupport")
    string(JSON label_SnowDesktop.ShellOpen GET "${catalog_json}" "process.open")
    string(JSON label_SnowDesktop.StartMenu GET "${catalog_json}" "process.startMenu")
    string(JSON label_SnowDesktop.GameGuard GET "${catalog_json}" "process.gameGuard")
    string(JSON label_SnowDesktop.IconRestore GET "${catalog_json}" "process.iconRestore")
    string(JSON label_SnowDesktop.Startup GET "${catalog_json}" "process.startup")
    string(JSON label_SnowDesktop.PackagedStartup GET "${catalog_json}" "process.packagedStartup")
    string(JSON label_SnowDesktop.Symbols GET "${catalog_json}" "process.symbols")
    string(JSON label_SnowDesktopDockMinimizeHost32 GET "${catalog_json}" "process.minimize")
    string(JSON label_SnowDesktopWallpaperInjector32 GET "${catalog_json}" "process.wallpaper")
    string(JSON label_SnowDesktopLauncher GET "${catalog_json}" "process.steamStart")
    string(JSON label_SnowDesktopSteamBridge GET "${catalog_json}" "process.steamBridge")
    string(JSON label_SnowDesktopWorkshopManager GET "${catalog_json}" "process.workshop")
    string(JSON label_snowwidget GET "${catalog_json}" "process.author")
    string(JSON label_SnowDesktop.WidgetPreview GET "${catalog_json}" "process.widgetPreview")
    string(JSON label_SnowDesktop.WidgetInstall GET "${catalog_json}" "process.widgetInstall")
    string(JSON label_SnowDesktop.NativePreview GET "${catalog_json}" "process.nativePreview")
    string(JSON label_SnowDesktop.SettingsPreview GET "${catalog_json}" "process.settingsPreview")
    string(JSON label_SnowDesktop.AnimationTest GET "${catalog_json}" "process.animationTest")
    set(langid "${_langid_${locale}}")
    set_property(GLOBAL APPEND PROPERTY SNOWDESKTOP_PROCESS_LANGUAGES "${langid}")
    foreach(image IN ITEMS
            SnowDesktop
            SnowDesktop.Settings
            SnowDesktop.Recovery
            SnowDesktop.ShellMenu
            SnowDesktop.Thermal
            SnowDesktopRive
            SnowDesktopWindowHelper
            SnowDesktop.ShellOpen
            SnowDesktop.StartMenu
            SnowDesktop.GameGuard
            SnowDesktop.IconRestore
            SnowDesktop.Startup
            SnowDesktop.PackagedStartup
            SnowDesktop.Symbols
            SnowDesktopDockMinimizeHost32
            SnowDesktopWallpaperInjector32
            SnowDesktopLauncher
            SnowDesktopSteamBridge
            SnowDesktopWorkshopManager
            snowwidget
            SnowDesktop.WidgetPreview
            SnowDesktop.WidgetInstall
            SnowDesktop.NativePreview
            SnowDesktop.SettingsPreview
            SnowDesktop.AnimationTest)
        if(NOT label_${image} MATCHES "^SnowDesktop .+" OR label_${image} MATCHES "[\n\r]")
            message(FATAL_ERROR "Invalid process name for ${image} in ${locale}")
        endif()
        set_property(GLOBAL PROPERTY "process.${image}.${langid}" "${label_${image}}")
    endforeach()
endforeach()

function(snowdesktop_write_process_version resource)
    get_filename_component(image "${SNOWDESKTOP_ORIGINAL_FILENAME}" NAME_WLE)
    get_property(languages GLOBAL PROPERTY SNOWDESKTOP_PROCESS_LANGUAGES)
    # The .NET apphost preserves the input sequence. Win32 looks up resource
    # IDs by binary search, so keep these fixed-width hexadecimal IDs sorted.
    list(SORT languages)
    file(READ "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/resources/version.rc.in" template)
    set(contents "#pragma code_page(65001)\n")
    foreach(SNOWDESKTOP_LANGID IN LISTS languages)
        get_property(SNOWDESKTOP_FILE_DESCRIPTION GLOBAL PROPERTY
            "process.${image}.${SNOWDESKTOP_LANGID}")
        if(NOT SNOWDESKTOP_FILE_DESCRIPTION)
            message(FATAL_ERROR "Missing process name for ${image} (${SNOWDESKTOP_LANGID})")
        endif()
        string(REPLACE "\\" "\\\\" SNOWDESKTOP_FILE_DESCRIPTION "${SNOWDESKTOP_FILE_DESCRIPTION}")
        string(REPLACE "\"" "\"\"" SNOWDESKTOP_FILE_DESCRIPTION "${SNOWDESKTOP_FILE_DESCRIPTION}")
        math(EXPR primary "0x${SNOWDESKTOP_LANGID} & 1023")
        math(EXPR sub "0x${SNOWDESKTOP_LANGID} >> 10")
        string(CONFIGURE "${template}" block @ONLY)
        string(APPEND contents "LANGUAGE ${primary}, ${sub}\n${block}\n")
    endforeach()
    file(CONFIGURE OUTPUT "${resource}" CONTENT "${contents}" @ONLY)
endfunction()
