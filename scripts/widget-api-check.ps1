<#
.SYNOPSIS
Checks the repository's widget packages against the target host's API migrations.
Use -PackagePath for a single unpacked package. No build, install or publication.
#>
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",
    [string]$PackagePath
)

$ErrorActionPreference = "Stop"
$repository = Split-Path -Parent $PSScriptRoot
Import-Module (Join-Path $PSScriptRoot "development_output.psm1") -Force
$output = Get-SnowDesktopDevelopmentOutput -RepositoryRoot $repository -Configuration $Configuration
$tool = Join-Path $output "snowwidget.exe"
$contract = & $tool api-contract | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or !$contract.ok -or $null -eq $contract.migrations) {
    throw "The target snowwidget must expose migrations in api-contract."
}

$packages = @(
    if ($PackagePath) {
        Get-Item -LiteralPath (Join-Path $PackagePath "widget.json")
    } else {
        foreach ($root in @("widgets", "developer_assets/workshop_widgets")) {
            Get-ChildItem -LiteralPath (Join-Path $repository $root) -Directory | ForEach-Object {
                $file = Join-Path $_.FullName "widget.json"
                if (Test-Path -LiteralPath $file -PathType Leaf) { Get-Item -LiteralPath $file }
            }
        }
    }
)
if (!$packages.Count) { throw "No widget packages found." }
$features = @($contract.migrations | Where-Object kind -eq "feature")
$findings = @(
    foreach ($file in $packages) {
        $directory = $file.DirectoryName
        $manifest = Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
        $lint = & $tool lint $directory | ConvertFrom-Json
        if ($LASTEXITCODE -ne 0 -and !$lint.issues) {
            "$directory - lint failed: $($lint | ConvertTo-Json -Compress -Depth 6)"
        }
        foreach ($issue in $lint.issues) {
            if ($issue.code -eq "api.migration" -or $issue.severity -eq "error") {
                $path = Join-Path $directory $issue.path
                "${path}:$($issue.line) [$($issue.code)] $($issue.message)"
            }
        }
        foreach ($entry in $features) {
            $current = @($manifest.requiredFeatures) + @($manifest.optionalFeatures)
            if ($current -ccontains $entry.name) {
                $line = Select-String -LiteralPath $file.FullName -SimpleMatch -Pattern ('"' + $entry.name + '"') |
                    Select-Object -First 1 -ExpandProperty LineNumber
                "$($file.FullName):$line Replace $($entry.name) with $($entry.replacement)."
            }
            if ($manifest.optionalFeatures -ccontains $entry.replacement) {
                "$($file.FullName) Declare $($entry.replacement) as required in an official package."
            }
        }
    }
)
$findings | Select-Object -Unique
"Checked $($packages.Count) packages. $(@($findings | Select-Object -Unique).Count) migration or lint errors."
if ($findings.Count) { exit 1 }
