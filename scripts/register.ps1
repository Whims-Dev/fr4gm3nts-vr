# Registers (or with -Remove, unregisters) the FragmentsVR driver with SteamVR.
param([switch]$Remove)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$driver = Join-Path $root 'driver_package\fragments'

$steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam').SteamPath -replace '/', '\'
$vrpathreg = Join-Path $steam 'steamapps\common\SteamVR\bin\win64\vrpathreg.exe'
if (-not (Test-Path $vrpathreg)) { throw "SteamVR not found at $vrpathreg" }

if ($Remove) {
    & $vrpathreg removedriver $driver
    Write-Host "Unregistered $driver"
} else {
    & $vrpathreg adddriver $driver
    Write-Host "Registered $driver"
}
& $vrpathreg show
