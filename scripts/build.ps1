# Builds everything on the PC side (driver, settings panel, fvrctl, fvr_enctest, installer program);
# the driver and panel go into driver_package/fragments/bin/win64.
# Usage:  .\scripts\build.ps1            (Release)
#         .\scripts\build.ps1 -Debug
#         .\scripts\build.ps1 -Discord   (your own copy: the panel with Discord voice; never for a release,
#                                         make_installer.ps1 refuses it)
param([switch]$Debug, [switch]$Discord)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$config = if ($Debug) { 'Debug' } else { 'RelWithDebInfo' }

# Load the MSVC x64 environment into this PowerShell session.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw 'Visual Studio C++ build tools not found.' }
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
# vcvars itself shells out to vswhere, which isn't on PATH by default.
$env:Path = "$(Split-Path $vswhere);$env:Path"
cmd /c "`"$vcvars`" >nul 2>nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
}

# winget-installed CMake/Ninja may not be on PATH in shells opened before the install.
foreach ($p in "$env:ProgramFiles\CMake\bin", "$env:LOCALAPPDATA\Microsoft\WinGet\Links") {
    if ((Test-Path $p) -and ($env:Path -notlike "*$p*")) { $env:Path = "$p;$env:Path" }
}

$build = Join-Path $root "build\$config"
$discordFlag = if ($Discord) { 'ON' } else { 'OFF' }
cmake -S $root -B $build -G Ninja "-DCMAKE_BUILD_TYPE=$config" "-DFVR_DISCORD=$discordFlag"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
cmake --build $build
if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }

Write-Host "Built: $root\driver_package\fragments\bin\win64\driver_fragments.dll"
