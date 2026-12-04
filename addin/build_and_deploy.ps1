# Builds the MccRvtConverter Revit 2023 add-in and (only with -Deploy) installs it for the current user.
#
#   .\addin\build_and_deploy.ps1                  # build only (Release), nothing is installed
#   .\addin\build_and_deploy.ps1 -Deploy          # build, then copy into %APPDATA%\Autodesk\Revit\Addins\2023
#   .\addin\build_and_deploy.ps1 -Uninstall       # remove the installed add-in
#   .\addin\build_and_deploy.ps1 -DisableStaleRevitService   # rename the stale RevitService.addin to .disabled
#
# Installing changes what Revit loads at start-up, so it is never done without -Deploy. Revit must be
# closed while installing (it locks the DLL). The add-in goes in its own folder so its files cannot
# clash with other add-ins in the shared Addins\2023 folder.
[CmdletBinding()]
param(
    [switch]$Deploy,
    [switch]$Uninstall,
    [switch]$DisableStaleRevitService,
    [string]$RevitDir = "C:\Program Files\Autodesk\Revit 2023",
    [string]$AddinsDir = (Join-Path $env:APPDATA "Autodesk\Revit\Addins\2023")
)
$ErrorActionPreference = "Stop"
$project = Join-Path $PSScriptRoot "MccRvtConverter\MccRvtConverter.csproj"
$host_project = Join-Path $PSScriptRoot "FakeRevitHost\FakeRevitHost.csproj"
$out = Join-Path $PSScriptRoot "MccRvtConverter\bin\Release"
$manifest = Join-Path $AddinsDir "MccRvtConverter.addin"
$target = Join-Path $AddinsDir "MccRvtConverter"

function Assert-RevitClosed {
    $running = @(Get-Process -Name Revit -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        throw "Revit is running (pid $($running.Id -join ', ')). Close it first: it locks the add-in files."
    }
}

if ($DisableStaleRevitService) {
    $stale = Join-Path $AddinsDir "RevitService.addin"
    if (Test-Path $stale) {
        Rename-Item -Path $stale -NewName "RevitService.addin.disabled"
        Write-Host "Renamed $stale to RevitService.addin.disabled (rename it back to re-enable)."
    } else {
        Write-Host "No RevitService.addin in $AddinsDir; nothing to do."
    }
    if (-not ($Deploy -or $Uninstall)) { return }
}

if ($Uninstall) {
    Assert-RevitClosed
    if (Test-Path $manifest) { Remove-Item $manifest }
    if (Test-Path $target) { Remove-Item $target -Recurse }
    Write-Host "MccRvtConverter removed from $AddinsDir."
    return
}

if (-not (Test-Path (Join-Path $RevitDir "RevitAPI.dll"))) { throw "RevitAPI.dll not found in $RevitDir (pass -RevitDir)." }
& dotnet build $project -c Release -nologo "-p:RevitDir=$RevitDir"
if ($LASTEXITCODE -ne 0) { throw "dotnet build failed for the add-in." }
& dotnet build $host_project -c Release -nologo
if ($LASTEXITCODE -ne 0) { throw "dotnet build failed for FakeRevitHost." }
Write-Host "Built $out\MccRvtConverter.dll"

if (-not $Deploy) {
    Write-Host "Not installed (pass -Deploy to install into $AddinsDir)."
    return
}

Assert-RevitClosed
New-Item -ItemType Directory -Force $target | Out-Null
Copy-Item (Join-Path $out "MccRvtConverter.dll") $target -Force
Copy-Item (Join-Path $out "MccRvtConverter.pdb") $target -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $out "MccRvtConverter.addin") $manifest -Force
Write-Host "Installed: $manifest -> $target\MccRvtConverter.dll"
Write-Host "Start Revit 2023; the add-in logs to $env:TEMP\MccRvtConverter.log and listens on \\.\pipe\mcc-rvt-converter."
