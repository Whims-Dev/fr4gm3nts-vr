# Downloads the third-party SDKs into third_party/ at the exact versions this project
# was built and tested with. Safe to re-run: anything already present is left alone.
#
#   OpenVR SDK          Valve, BSD-3       driver + fvrctl headers, openvr_api
#   nv-codec-headers    FFmpeg, MIT        NVENC API header (encoder ships with the GPU driver)
#   Dear ImGui          Omar Cornut, MIT   settings panel UI (SteamVR dashboard tab)
#   OpenXR loader AAR   Khronos, Apache-2  Quest app: OpenXR headers + libopenxr_loader.so
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tp = Join-Path $root 'third_party'
New-Item -ItemType Directory -Force $tp | Out-Null

function Get-GitPinned($name, $url, $commit) {
    $dir = Join-Path $tp $name
    if (Test-Path $dir) { Write-Host "$name already present"; return }
    git clone --filter=blob:none --no-checkout $url $dir
    git -C $dir checkout --quiet $commit
    if ($LASTEXITCODE -ne 0) { throw "checkout of $name at $commit failed" }
    Write-Host "$name at $commit"
}

Get-GitPinned 'openvr' 'https://github.com/ValveSoftware/openvr.git' '0924064316de3effbcd1acf1e309182a2deb1c05' # v2.15.6
Get-GitPinned 'nv-codec-headers' 'https://github.com/FFmpeg/nv-codec-headers.git' 'f2053071ea93137255b6dcf42e9b4c9e0965a44e' # NVENC API 13.1
Get-GitPinned 'imgui' 'https://github.com/ocornut/imgui.git' '1ddd7ee13d12cf2663ca175141e38398fab39711' # v1.93.1 (settings panel)

$xr = Join-Path $tp 'openxr'
if (-not (Test-Path (Join-Path $xr 'aar\prefab'))) {
    New-Item -ItemType Directory -Force $xr | Out-Null
    $aar = Join-Path $xr 'loader.aar'
    Invoke-WebRequest 'https://repo1.maven.org/maven2/org/khronos/openxr/openxr_loader_for_android/1.1.65/openxr_loader_for_android-1.1.65.aar' -OutFile $aar
    $sha1 = (Get-FileHash $aar -Algorithm SHA1).Hash.ToLower()
    if ($sha1 -ne 'b81c1049f63302428fbf473d1b310de51c32b969') { Remove-Item $aar; throw "OpenXR loader checksum mismatch ($sha1)" }
    # Expand-Archive only accepts .zip names; an .aar is a zip, so unpack it directly.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($aar, (Join-Path $xr 'aar'))
    Write-Host 'OpenXR loader 1.1.65 (checksum verified)'
} else {
    Write-Host 'OpenXR loader already present'
}
