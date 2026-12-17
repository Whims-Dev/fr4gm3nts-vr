# Builds the Quest app into build\quest\FragmentsVR.apk without Gradle:
#   CMake + NDK -> libfragments.so, javac + d8 -> classes.dex, aapt2 -> APK shell, add native libs
#   and the dex, zipalign, sign.
#
#   .\quest\build.ps1            build
#   .\quest\build.ps1 -Install   build, install on the connected headset, and launch
param([switch]$Install, [int]$VersionCode = 0) # -VersionCode N: override the release one (self-update tests)

$ErrorActionPreference = 'Stop'
$quest = $PSScriptRoot
$root = Split-Path -Parent $quest
$out = Join-Path $root 'build\quest'
New-Item -ItemType Directory -Force $out | Out-Null

# The app's version follows the release (tools\version.h), so every release is a newer Android
# versionCode and the PC can update the headset: major*1000000 + minor*10000 + patch*100 + stage,
# stage = alpha 10+n, beta 50+n, rc 80+n, final 99 ("0.1.1-beta" -> 10150, "0.2.0-rc.2" -> 20082).
$versionName = ([regex]::Match((Get-Content (Join-Path $root 'tools\version.h') -Raw), 'FVR_VERSION "([^"]+)"')).Groups[1].Value
$m = [regex]::Match($versionName, '^(\d+)\.(\d+)\.(\d+)(?:-(alpha|beta|rc)\.?(\d+)?)?$')
if (-not $m.Success) { throw "Can't turn version '$versionName' into an Android versionCode." }
$stage = 99
if ($m.Groups[4].Success) { $stage = @{ alpha = 10; beta = 50; rc = 80 }[$m.Groups[4].Value]; if ($m.Groups[5].Success) { $stage += [int]$m.Groups[5].Value } }
$releaseCode = [int]$m.Groups[1].Value * 1000000 + [int]$m.Groups[2].Value * 10000 + [int]$m.Groups[3].Value * 100 + $stage
if ($VersionCode -le 0) { $VersionCode = $releaseCode }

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

# 1b. The small Java part (SelfUpdate: Android's installer has no native API)
$classes = Join-Path $out 'classes'
Remove-Item -Recurse -Force $classes -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $classes | Out-Null
$javaFiles = @(Get-ChildItem (Join-Path $quest 'java') -Recurse -Filter *.java | ForEach-Object FullName)
# (javac notes go to stderr, which -ErrorAction Stop would treat as a failure: judge by the exit code)
$ErrorActionPreference = 'Continue'
& javac --release 8 -Xlint:-deprecation -Xlint:-options -classpath $androidJar -d $classes @javaFiles 2>&1 | ForEach-Object { "$_" }
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE -ne 0) { throw 'javac failed.' }
$classFiles = @(Get-ChildItem $classes -Recurse -Filter *.class | ForEach-Object FullName)
& "$buildTools\d8.bat" --release --min-api 29 --lib $androidJar --output $out @classFiles
if ($LASTEXITCODE -ne 0) { throw 'd8 failed.' }

# 2. APK shell from the manifest + compiled resources (just the app icon)
$resZip = Join-Path $out 'res.zip'
& "$buildTools\aapt2.exe" compile --dir (Join-Path $quest 'res') -o $resZip
if ($LASTEXITCODE -ne 0) { throw 'aapt2 compile failed.' }
$unsigned = Join-Path $out 'unsigned.apk'
& "$buildTools\aapt2.exe" link -o $unsigned --manifest (Join-Path $quest 'AndroidManifest.xml') -I $androidJar `
    --min-sdk-version 29 --target-sdk-version 33 --debug-mode -R $resZip --auto-add-overlay `
    --version-code $VersionCode --version-name $versionName --replace-version
if ($LASTEXITCODE -ne 0) { throw 'aapt2 link failed.' }

# 3. Native libraries into lib/arm64-v8a/
$loader = Join-Path $root 'third_party\openxr\aar\prefab\modules\openxr_loader\libs\android.arm64-v8a\libopenxr_loader.so'
$libs = @((Join-Path $cmakeBuild 'libfragments.so'), $loader)
python -I -c @"
import sys, zipfile, os
apk = sys.argv[1]
with zipfile.ZipFile(apk, 'a', zipfile.ZIP_DEFLATED) as z:
    for lib in sys.argv[3:]:
        z.write(lib, 'lib/arm64-v8a/' + os.path.basename(lib))
    z.write(sys.argv[2], 'classes.dex')
"@ $unsigned (Join-Path $out 'classes.dex') @libs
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
# The PC side reads this to know which version it carries (and only offers updates when it exists).
Set-Content -Path "$apk.version" -Value $VersionCode -Encoding ascii
Write-Host "Built: $apk ($([math]::Round((Get-Item $apk).Length / 1MB, 2)) MB, version $versionName, code $VersionCode)"

if ($Install) {
    $adb = (Get-Command adb -ErrorAction SilentlyContinue).Source
    if (-not $adb) { $adb = 'C:\platform-tools\adb.exe' }
    & $adb install -r $apk
    if ($LASTEXITCODE -ne 0) { throw 'adb install failed (is the headset plugged in with USB debugging allowed?).' }
    & $adb shell am start -n com.fragmentsvr.client/android.app.NativeActivity
}
