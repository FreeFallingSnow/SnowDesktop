@echo off
setlocal
call "%~dp0powershell_runtime.bat"
if errorlevel 1 exit /b 2
rem SHIFT also changes %%0; preserve the entry point before consuming arguments.
set "SNOWDESKTOP_BUILD_SCRIPT_DIR=%~dp0"
cd /d "%SNOWDESKTOP_BUILD_SCRIPT_DIR%.."

rem Shared-directory collaboration commands reuse the standard build below.
if /i "%~1"=="run" goto persistent
if /i "%~1"=="candidate" goto candidate
if /i "%~1"=="diagnose" goto diagnose
if /i "%~1"=="task-open" goto collaboration
if /i "%~1"=="task-new" goto collaboration
if /i "%~1"=="task-stage" goto collaboration
if /i "%~1"=="task-close" goto collaboration
if /i "%~1"=="task-list" goto collaboration
if /i "%~1"=="evidence-list" goto collaboration
if /i "%~1"=="acceptance-list" goto collaboration
if /i "%~1"=="acceptance-start" goto collaboration
if /i "%~1"=="acceptance-complete" goto collaboration
if /i "%~1"=="acceptance-record" goto collaboration
if /i "%~1"=="acceptance-commit" goto collaboration
if /i "%~1"=="event-post" goto collaboration
if /i "%~1"=="event-read" goto collaboration
if /i "%~1"=="event-wait" goto collaboration
if /i "%~1"=="event-ack" goto collaboration
if /i "%~1"=="edit-verify" goto collaboration
if /i "%~1"=="watch" goto localwait
if /i "%~1"=="resource" goto resource
if /i "%~1"=="notes" goto notes
if /i "%~1"=="feedback" goto feedback
if /i "%~1"=="review" goto review
if /i "%~1"=="ready-and-wait" goto observation
if /i "%~1"=="repair" goto collaboration
if /i "%~1"=="repair-abandon" goto collaboration
if /i "%~1"=="begin" goto collaboration
if /i "%~1"=="finish" goto observation
if /i "%~1"=="status" goto observation
if /i "%~1"=="recover" goto observation
if /i "%~1"=="ready" goto collaboration
if /i "%~1"=="wait" goto observation
if /i "%~1"=="check" goto collaboration
if /i "%~1"=="plan" goto collaboration

if /i "%~1"=="claim" goto collaboration

if /i "%~1"=="commit" goto collaboration

if /i "%~1"=="issue" goto collaboration

set "RELOAD_SHELL="
set "CLOSE_APPLICATION="
if /i "%~1"=="--reload-shell" (
    set "RELOAD_SHELL=1"
    shift
)
if /i "%~1"=="--close-application" (
    set "CLOSE_APPLICATION=1"
    shift
)
if defined RELOAD_SHELL if defined CLOSE_APPLICATION exit /b 2
if not "%~1"=="" (
    echo Usage: scripts\build.bat [--reload-shell ^| --close-application]
    echo Collaboration: scripts\build.bat begin ID ^| finish ID -Batch BATCH ^| status ^| recover -Batch BATCH
    exit /b 2
)

set "RELOAD_SHELL_ARG="
if defined RELOAD_SHELL set "RELOAD_SHELL_ARG=-ReloadShell"
if defined CLOSE_APPLICATION set "RELOAD_SHELL_ARG=-CloseApplication"
rem Acquire execution authority before any preflight/process action or output write.
if defined SNOWDESKTOP_EXECUTION_TOKEN goto leased
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_entry.ps1 -Action release %RELOAD_SHELL_ARG%
exit /b %ERRORLEVEL%
:persistent
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_run.ps1" %* -CliSummary
exit /b %ERRORLEVEL%
:candidate
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_candidate.ps1" %*
exit /b %ERRORLEVEL%
:leased
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_entry.ps1 -Action verify
if %ERRORLEVEL% NEQ 0 exit /b 2

if defined RELOAD_SHELL (
    "%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_preflight.ps1" -ReloadShell
) else (
  if defined CLOSE_APPLICATION (
    "%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_preflight.ps1" -CloseApplication
  ) else (
    "%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_preflight.ps1"
  )
)
rem PowerShell startup failures can return a negative exit code.
if %ERRORLEVEL% NEQ 0 exit /b 3

:configure
echo === Configuring CMake (Release preset) ===
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_command.ps1 -Operation configure -Preset release
if %ERRORLEVEL% NEQ 0 (
    echo CMake configure FAILED
    exit /b 1
)

echo.
echo === Building SnowDesktop.exe, Steam launcher, Workshop Manager, Steam Bridge and snowwidget.exe ===
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_command.ps1 -Operation build -Preset release
if %ERRORLEVEL% NEQ 0 (
    echo SnowDesktop build FAILED
    exit /b 1
)

echo.
echo === Configuring 32-bit Wallpaper Engine one-shot capture helper ===
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_command.ps1 -Operation configure -Directory .build\wallpaper_hook32 -Source src\wallpaper_hook -Architecture Win32 -Output "%CD%/.build/Release"
if %ERRORLEVEL% NEQ 0 (
    echo 32-bit Wallpaper Engine helper configure FAILED
    exit /b 1
)

echo.
echo === Building 32-bit Wallpaper Engine Hook and injector ===
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_command.ps1 -Operation build -Directory .build\wallpaper_hook32 -Configuration Release -Targets SnowDesktopWallpaperCapture32
if %ERRORLEVEL% NEQ 0 (
    echo 32-bit Wallpaper Engine helper build FAILED
    exit /b 1
)

echo.
echo === Arranging private runtime directory ===
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_command.ps1 -Operation arrange -Output "%CD%\.build\Release"
if %ERRORLEVEL% NEQ 0 (
    echo Build output arrangement FAILED
    exit /b 1
)

echo.
echo === Build complete ===
echo SnowDesktop.exe: .build\Release\SnowDesktop.exe
echo Steam launcher: .build\Release\SnowDesktopLauncher.exe
echo Steam bridge: .build\Release\SnowDesktopSteamBridge.exe
echo Workshop manager: .build\Release\SnowDesktopWorkshopManager.exe
echo Widget package tool: .build\Release\snowwidget.exe
echo Runtime directory: .build\Release\SnowDesktop.Runtime
echo Taskbar appearance Hook: .build\Release\SnowDesktop.Runtime\SnowDesktopTaskbarHook.dll
echo Wallpaper Engine 64-bit Hook: .build\Release\SnowDesktop.Runtime\SnowDesktopWallpaperHook.dll
echo Wallpaper Engine 32-bit Hook: .build\Release\SnowDesktop.Runtime\SnowDesktopWallpaperHook32.dll
echo Wallpaper Engine 32-bit injector: .build\Release\SnowDesktop.Runtime\SnowDesktopWallpaperInjector32.exe
echo.
echo For a version release, run scripts\release.bat to open the unified release center.
echo Agent and automation usage is available through scripts\release.bat COMMAND.
exit /b 0

:localwait
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_runtime.ps1" watch %*
exit /b %ERRORLEVEL%

:collaboration
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_manager.ps1 %*
exit /b %ERRORLEVEL%

:observation
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File scripts\build_manager.ps1 %* -CliSummary
exit /b %ERRORLEVEL%

:diagnose
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_diagnose.ps1" %*
exit /b %ERRORLEVEL%

:resource
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_runtime.ps1" resource %*
exit /b %ERRORLEVEL%

:review
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_runtime.ps1" review %*
exit /b %ERRORLEVEL%

:feedback
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_runtime.ps1" feedback %*
exit /b %ERRORLEVEL%

:notes
"%SNOWDESKTOP_ENTRY_POWERSHELL%" -NoProfile -File "%SNOWDESKTOP_BUILD_SCRIPT_DIR%build_runtime.ps1" notes %*
exit /b %ERRORLEVEL%
