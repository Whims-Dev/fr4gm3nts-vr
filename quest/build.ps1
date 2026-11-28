# Builds the Quest app into build\quest\FragmentsVR.apk without Gradle:
#   CMake + NDK -> libfragments.so, aapt2 -> APK shell, add native libs, zipalign, sign.
#
#   .\quest\build.ps1            build
#   .\quest\build.ps1 -Install   build, install on the connected headset, and launch
param([switch]$Install)

$ErrorActionPreference = 'Stop'
$quest = $PSScriptRoot
$root = Split-Path -Parent $quest
$out = Join-Path $root 'build\quest'
New-Item -ItemType Directory -Force $out | Out-Null

$sdk = 'D:\Android\Sdk'
$ndk = Join-Path $sdk 'ndk\29.0.14206865'
$buildTools = Join-Path $sdk 'build-tools\36.0.0'
$androidJar = Join-Path $sdk 'platforms\android-34\android.jar'
$env:JAVA_HOME = (Get-ChildItem 'C:\Program Files\Eclipse Adoptium' -Directory | Where-Object Name -like 'jdk-17*' | Select-Object -First 1).FullName
$env:Path = "$env:JAVA_HOME\bin;$env:ProgramFiles\CMake\bin;$env:LOCALAPPDATA\Microsoft\WinGet\Links;$env:Path"
$ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if (-not $ninja) {
    $ninja = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Recurse -Filter ninja.exe | Select-Object -First 1 -ExpandProperty FullName
}

# 1. Native code
$cmakeBuild = Join-Path $out 'cmake'
cmake -S $quest -B $cmakeBuild -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake" `
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
cmake --build $cmakeBuild
if ($LASTEXITCODE -ne 0) { throw 'Native build failed.' }

# 2. APK shell from the manifest + compiled resources (just the app icon; no Java code)
$resZip = Join-Path $out 'res.zip'
& "$buildTools\aapt2.exe" compile --dir (Join-Path $quest 'res') -o $resZip
if ($LASTEXITCODE -ne 0) { throw 'aapt2 compile failed.' }
$unsigned = Join-Path $out 'unsigned.apk'
& "$buildTools\aapt2.exe" link -o $unsigned --manifest (Join-Path $quest 'AndroidManifest.xml') -I $androidJar `
    --min-sdk-version 29 --target-sdk-version 32 --debug-mode -R $resZip --auto-add-overlay
if ($LASTEXITCODE -ne 0) { throw 'aapt2 link failed.' }

# 3. Native libraries into lib/arm64-v8a/
$loader = Join-Path $root 'third_party\openxr\aar\prefab\modules\openxr_loader\libs\android.arm64-v8a\libopenxr_loader.so'
$libs = @((Join-Path $cmakeBuild 'libfragments.so'), $loader)
python -I -c @"
import sys, zipfile, os
apk = sys.argv[1]
with zipfile.ZipFile(apk, 'a', zipfile.ZIP_DEFLATED) as z:
    for lib in sys.argv[2:]:
        z.write(lib, 'lib/arm64-v8a/' + os.path.basename(lib))
"@ $unsigned @libs
if ($LASTEXITCODE -ne 0) { throw 'Adding native libraries failed.' }

# 4. Align and sign with a local debug key (created once, kept next to this script)
$aligned = Join-Path $out 'aligned.apk'
& "$buildTools\zipalign.exe" -f -p 4 $unsigned $aligned
if ($LASTEXITCODE -ne 0) { throw 'zipalign failed.' }

$keystore = Join-Path $quest 'debug.keystore'
if (-not (Test-Path $keystore)) {
    # keytool reports progress on stderr; run it through cmd so that isn't treated as an error.
    cmd /c "keytool -genkeypair -keystore `"$keystore`" -storepass android -keypass android -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 -dname `"CN=FragmentsVR Debug`" 2>nul"
    if ($LASTEXITCODE -ne 0) { throw 'keytool failed.' }
}
$apk = Join-Path $out 'FragmentsVR.apk'
& "$buildTools\apksigner.bat" sign --ks $keystore --ks-pass pass:android --key-pass pass:android --out $apk $aligned
if ($LASTEXITCODE -ne 0) { throw 'apksigner failed.' }
Write-Host "Built: $apk ($([math]::Round((Get-Item $apk).Length / 1MB, 2)) MB)"

if ($Install) {
    $adb = (Get-Command adb -ErrorAction SilentlyContinue).Source
    if (-not $adb) { $adb = 'C:\platform-tools\adb.exe' }
    & $adb install -r $apk
    if ($LASTEXITCODE -ne 0) { throw 'adb install failed (is the headset plugged in with USB debugging allowed?).' }
    & $adb shell am start -n com.fragmentsvr.client/android.app.NativeActivity
}
