# Builds the installer: build\installer\FragmentsVR-Setup-<version>.exe
# It is the wizard (build\installer\base\fvr_setup.exe, built by scripts\build.ps1) with the files to
# install appended: the driver package, the Quest APK and adb. See tools/fvr_setup/main.cpp for the layout.
# Build the driver/panel (scripts\build.ps1) and the Quest app (quest\build.ps1) first.
# Usage: .\scripts\make_installer.ps1 [-AdbDir C:\platform-tools]
param([string]$AdbDir = 'C:\platform-tools')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$base = Join-Path $root 'build\installer\base\fvr_setup.exe'
$apk = Join-Path $root 'build\quest\FragmentsVR.apk'
$pkg = Join-Path $root 'driver_package\fragments'
foreach ($f in $base, $apk, "$apk.version", (Join-Path $pkg 'bin\win64\driver_fragments.dll'), (Join-Path $pkg 'bin\win64\fvr_settings.exe')) {
    if (-not (Test-Path $f)) { throw "Missing $f. Build everything first (scripts\build.ps1, quest\build.ps1)." }
}
foreach ($f in 'adb.exe', 'AdbWinApi.dll', 'AdbWinUsbApi.dll', 'NOTICE.txt') {
    if (-not (Test-Path (Join-Path $AdbDir $f))) { throw "Missing $f in $AdbDir (platform-tools)." }
}
# The panel must be a release build: Discord voice is for the developer's own copy only (scripts\build.ps1 -Discord).
$panelBytes = [IO.File]::ReadAllBytes((Join-Path $pkg 'bin\win64\fvr_settings.exe'))
if ([Text.Encoding]::ASCII.GetString($panelBytes).Contains('FVR_DISCORD_BUILD')) {
    throw 'This panel was built with Discord voice (build.ps1 -Discord). Rebuild with scripts\build.ps1 (no -Discord) first.'
}
$version = ([regex]::Match((Get-Content (Join-Path $root 'tools\version.h') -Raw), 'FVR_VERSION "([^"]+)"')).Groups[1].Value

# What goes in: relative path inside the install folder -> source file.
$files = [ordered]@{}
Get-ChildItem $pkg -Recurse -File | Where-Object { $_.Extension -notin '.pdb', '.ilk', '.log' -and $_.Name -notlike '*.old.exe' } | ForEach-Object {
    $files['fragments/' + $_.FullName.Substring($pkg.Length + 1).Replace('\', '/')] = $_.FullName
}
$files['quest/FragmentsVR.apk'] = $apk
$files['quest/FragmentsVR.apk.version'] = "$apk.version" # its Android versionCode: lets the PC update the headset
$files['THIRD_PARTY_NOTICES.md'] = Join-Path $root 'THIRD_PARTY_NOTICES.md'
foreach ($f in 'adb.exe', 'AdbWinApi.dll', 'AdbWinUsbApi.dll', 'NOTICE.txt') { $files["tools/adb/$f"] = Join-Path $AdbDir $f }

$outDir = Join-Path $root 'build\installer'
$out = Join-Path $outDir "FragmentsVR-Setup-$version.exe"
Copy-Item $base $out -Force
$fs = [IO.File]::Open($out, 'Append')
try {
    $start = $fs.Length
    $w = New-Object IO.BinaryWriter($fs)
    $w.Write([Text.Encoding]::ASCII.GetBytes('FVRPAY01'))
    $w.Write([uint32]$files.Count)
    foreach ($e in $files.GetEnumerator()) {
        $name = [Text.Encoding]::UTF8.GetBytes($e.Key)
        $data = [IO.File]::ReadAllBytes($e.Value)
        $w.Write([uint16]$name.Length); $w.Write($name)
        $w.Write([uint64]$data.Length); $w.Write($data)
    }
    $w.Write([uint64]$start)
    $w.Write([Text.Encoding]::ASCII.GetBytes('FVRFOOT1'))
    $w.Flush()
} finally { $fs.Close() }
'{0} files, {1:N1} MB -> {2}' -f $files.Count, ((Get-Item $out).Length / 1MB), $out
# The panel's update check downloads this beside the installer and compares it (attach both to the GitHub release).
$hash = (Get-FileHash $out -Algorithm SHA256).Hash.ToLower()
$lines = @("$hash  $(Split-Path $out -Leaf)")
# Then the files that need SteamVR closed (tools\live_files.h), so the panel can tell before downloading whether
# this update changes any of them. "#" lines: older panels read only the first 64 characters, under 4096 in all.
$live = [regex]::Matches(([regex]::Match((Get-Content (Join-Path $root 'tools\live_files.h') -Raw), '(?s)kLiveFiles\[\] = \{(.*?)\}')).Groups[1].Value, '"([^"]+)"') | ForEach-Object { $_.Groups[1].Value }
if (-not $live) { throw 'Could not read the list in tools\live_files.h.' }
foreach ($e in $files.GetEnumerator()) {
    if (-not ($live | Where-Object { $e.Key.StartsWith($_, [StringComparison]::Ordinal) })) {
        $lines += "# steamvr $((Get-FileHash $e.Value -Algorithm SHA256).Hash.ToLower()) $($e.Key)"
    }
}
if (-not ($lines -like '*/driver_fragments.dll')) { throw 'The driver is missing from the list of files that need SteamVR closed.' }
Set-Content -Path "$out.sha256" -Value $lines -Encoding ascii
if ((Get-Item "$out.sha256").Length -gt 3500) { throw 'The .sha256 file is too long: panels up to 0.1.17 refuse more than 4 KB.' }
'sha256 {0} -> {1}.sha256' -f $hash, $out
