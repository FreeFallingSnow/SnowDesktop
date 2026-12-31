[CmdletBinding()]
param([string] $HostExecutable)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$binding = Join-Path $root 'connection.json'
$design = Join-Path $root 'references\design'

if (-not $HostExecutable) {
    if (Test-Path -LiteralPath $binding -PathType Leaf) {
        $connection = Get-Content -LiteralPath $binding -Raw -Encoding UTF8 | ConvertFrom-Json
        $HostExecutable = $connection.executablePath
        if ($HostExecutable -notmatch '^(?:[a-zA-Z]:[\\/]|\\\\)') {
            throw 'Invalid Skill binding. Specify the trusted -HostExecutable explicitly.'
        }
    }
    elseif ((Split-Path -Leaf (Split-Path -Parent $root)) -eq 'widgets') {
        $HostExecutable = Join-Path (Split-Path -Parent (Split-Path -Parent $root)) 'SnowDesktop.exe'
    }
}
if (-not $HostExecutable -or -not (Test-Path -LiteralPath $HostExecutable -PathType Leaf)) {
    throw 'Target installation unavailable. Pass -HostExecutable with the intended SnowDesktop.exe path.'
}
$target = Get-Item -LiteralPath $HostExecutable
$cli = Get-Item -LiteralPath (Join-Path $target.DirectoryName 'snowwidget.exe')
if ($target.Name -ne 'SnowDesktop.exe' -or $target.VersionInfo.ProductName -ne 'SnowDesktop' -or
    $cli.VersionInfo.ProductName -ne 'SnowDesktop' -or
    $target.VersionInfo.ProductVersion -ne $cli.VersionInfo.ProductVersion) {
    throw 'Select a matching pair of SnowDesktop.exe and snowwidget.exe from the same installation.'
}
$info = & $cli.FullName capabilities | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or -not $info.ok -or $info.version -ne $target.VersionInfo.ProductVersion) {
    throw 'Could not confirm the target authoring tool. Inspect this installation before continuing.'
}
# The host directory also supplies the Bridge's side-by-side runtime assembly.
$bridge = Get-Item -LiteralPath (Join-Path $target.DirectoryName 'SnowDesktopSteamBridge.exe') -ErrorAction SilentlyContinue
[pscustomobject]@{
    HostExe = $target.FullName
    SnowWidget = $cli.FullName
    SteamBridge = if ($bridge -and $bridge.VersionInfo.ProductVersion -eq $info.version) { $bridge.FullName }
    DesignGuides = if (Test-Path -LiteralPath $design -PathType Container) { $design }
    Version = $info.version
    HasDocs = $info.commands -contains 'docs'
    SchemaVersions = $info.executableSchemaVersions
    ApiVersions = $info.executableApiVersions
}
