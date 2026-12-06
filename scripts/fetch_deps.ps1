# Downloads the third-party SDKs into third_party/ at the exact versions this project
# was built and tested with. Safe to re-run: anything already present is left alone.
#
#   OpenVR SDK          Valve, BSD-3       driver + fvrctl headers, openvr_api
#   nv-codec-headers    FFmpeg, MIT        NVENC API header (encoder ships with the GPU driver)
#   AMF SDK headers     AMD, MIT           AMF API headers for AMD GPUs (runtime ships with the GPU driver)
#   Dear ImGui          Omar Cornut, MIT   settings panel UI (SteamVR dashboard tab)
#   OpenXR loader AAR   Khronos, Apache-2  Quest app: OpenXR headers + libopenxr_loader.so
#   Lua 5.4.9           PUC-Rio, MIT       settings panel add-ons (scripts in Documents\FragmentsVR\Add-ons)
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

# AMF: only the public headers (the repo also carries large prebuilt samples and binaries).
$amf = Join-Path $tp 'amf'
if (-not (Test-Path (Join-Path $amf 'amf\public\include\core\Factory.h'))) {
    git clone --filter=blob:none --no-checkout --sparse 'https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git' $amf
    git -C $amf sparse-checkout set --no-cone '/amf/public/include/' '/LICENSE.txt'
    git -C $amf checkout --quiet '57ee0cfb0e1a08d9041f77435653794c1b012be0' # v1.5.3
    if ($LASTEXITCODE -ne 0) { throw 'checkout of AMF failed' }
    Write-Host 'AMF headers at v1.5.3'
} else {
    Write-Host 'AMF already present'
}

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

$lua = Join-Path $tp 'lua'
if (-not (Test-Path (Join-Path $lua 'src\lua.h'))) {
    $tmp = Join-Path $tp 'lua-download'
    New-Item -ItemType Directory -Force $tmp | Out-Null
    $tgz = Join-Path $tmp 'lua-5.4.9.tar.gz'
    Invoke-WebRequest 'https://www.lua.org/ftp/lua-5.4.9.tar.gz' -OutFile $tgz
    $sha = (Get-FileHash $tgz -Algorithm SHA256).Hash.ToLower()
    if ($sha -ne '2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6') { Remove-Item -Recurse $tmp; throw "Lua checksum mismatch ($sha)" }
    tar -xzf $tgz -C $tmp
    New-Item -ItemType Directory -Force (Join-Path $lua 'src') | Out-Null
    # The library only: lua.c / luac.c are the standalone interpreter and compiler.
    Get-ChildItem (Join-Path $tmp 'lua-5.4.9\src') -Include *.c, *.h, *.hpp -Recurse |
        Where-Object { $_.Name -notin 'lua.c', 'luac.c' } | Copy-Item -Destination (Join-Path $lua 'src')
    Copy-Item (Join-Path $tmp 'lua-5.4.9\README') $lua
    Remove-Item -Recurse $tmp
    Write-Host 'Lua 5.4.9 (checksum verified)'
} else {
    Write-Host 'Lua already present'
}
