# Did a change alter how the panel looks or what the add-ons do? Draws every page and card with the panel you
# saved earlier and with the one just built, and compares them. No SteamVR needed (so it can't check what only
# happens there: opening and placing cards, lasers, grabbing).
# Usage:  .\scripts\check_panel.ps1 -Save       before the change: keeps the built panel as the one to compare with
#         .\scripts\build.ps1                   (build both the same way: both with -Discord or both without)
#         .\scripts\check_panel.ps1             after it: lists what differs; exit code 1 if anything does
#         .\scripts\check_panel.ps1 -Log <file> the add-ons run over this VRChat log (default: your newest)
# The pictures stay in build\panel_check (old, new) to look at. Close SteamVR first: it can't run beside the live panel.
param([switch]$Save, [string]$Log)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'driver_package\fragments\bin\win64'
$work = Join-Path $root 'build\panel_check'
$saved = Join-Path $work 'saved'
if ($work -match ' ') { throw "The panel's --screenshot can't take a path with spaces: $work" }

function Copy-Panel([string]$from, [string]$to) {
    if (Test-Path $to) { Remove-Item $to -Recurse -Force -Confirm:$false }
    New-Item -ItemType Directory -Force $to | Out-Null
    Get-ChildItem $from -File | Where-Object { $_.Name -eq 'fvr_settings.exe' -or $_.Extension -in '.dll', '.png', '.wav' } | Copy-Item -Destination $to
    Copy-Item (Join-Path $from 'addons') $to -Recurse
}

if (-not (Test-Path "$bin\fvr_settings.exe")) { throw 'No built panel: run scripts\build.ps1 first.' }
if ($Save) {
    Copy-Panel $bin $saved
    Write-Host "Saved the built panel ($((Get-FileHash "$saved\fvr_settings.exe").Hash.Substring(0, 8))). Make your change, build, then run this without -Save."
    exit 0
}
if (-not (Test-Path "$saved\fvr_settings.exe")) { throw 'Nothing to compare with: run this with -Save before making the change.' }
if (Get-Process fvr_settings -ErrorAction SilentlyContinue) { throw 'The panel is running: close SteamVR first.' }

# The same made-up folder for the Files card every time (names with accents, Japanese and an emoji).
$files = Join-Path $work 'files'
New-Item -ItemType Directory -Force $files | Out-Null
foreach ($name in 'plain.txt', "h$([char]0xE9)llo $([char]0xD83C)$([char]0xDFB5).txt", "$([char]0x66F2).mp3") {
    [IO.File]::WriteAllText("$files\$name", 'x')
    [IO.File]::SetLastWriteTime("$files\$name", [datetime]'2026-01-02 12:00')
}

# What to draw: name, arguments, test hooks (the panel also writes <name>_wrist.png, _files.png... beside it).
$pages = ([regex]::Match([IO.File]::ReadAllText("$root\tools\fvr_settings\panel.h"), 'kPages\[\] = \{([^}]*)\}').Groups[1].Value -split ',').Count
if ($pages -lt 2) { throw "Couldn't find kPages in panel.h" }
$shots = @(0..($pages - 1) | ForEach-Object { , @("page$_", "--page $_ --healthy --demo-store", @{}) })
$shots += , @('media', '--page 0 --media-card --lyrics', @{})
$shots += , @('sound', '--page 0 --sound-card --stats --floating', @{})
$shots += , @('files', '--page 0', @{ FVR_SHOT_FILES = $files })
$shots += , @('keys', '--page 0', @{ FVR_SHOT_FILES = $files; FVR_SHOT_KEYS = '1' })
$shots += , @('voice', '--page 8', @{ FVR_SHOT_VOICE = '1' })
$shots += , @('gadget', '--page 8', @{ FVR_SHOT_GADGET = '1' })

# The old panel runs twice: what differs between those two moves by itself (an animation) and is ignored. They can
# agree by chance, so a picture that seems changed is drawn a few more times before it counts.
$sides = 'old', 'again', 'new'
foreach ($s in $sides) {
    Copy-Panel $(if ($s -eq 'new') { $bin } else { $saved }) "$work\bin_$s"
    if (Test-Path "$work\$s") { Remove-Item "$work\$s" -Recurse -Force -Confirm:$false }
    New-Item -ItemType Directory -Force "$work\$s" | Out-Null
}
$failed = @()
function Invoke-Sides([string]$what, [scriptblock]$arguments, [int]$seconds) {
    $running = foreach ($s in $sides) {
        $p = Start-Process "$work\bin_$s\fvr_settings.exe" -ArgumentList (& $arguments $s) -WorkingDirectory "$work\bin_$s" -WindowStyle Hidden -PassThru
        $null = $p.Handle # (or ExitCode stays empty)
        [pscustomobject]@{ Side = $s; Process = $p }
    }
    foreach ($r in $running) {
        if (-not $r.Process.WaitForExit($seconds * 1000)) {
            Stop-Process -Id $r.Process.Id -Force -Confirm:$false
            $script:failed += "$what ($($r.Side)): no answer in $seconds s"
        } elseif ($r.Process.ExitCode -ne 0) {
            $script:failed += "$what ($($r.Side)): exit code $($r.Process.ExitCode)"
        }
    }
}
function Invoke-Shot($shot) {
    $name, $extra, $hooks = $shot
    $env:FVR_FXTIME = '1' # effects frozen
    foreach ($k in $hooks.Keys) { Set-Item "env:$k" $hooks[$k] }
    try {
        Invoke-Sides $name { param($s) "--screenshot $work\$s\$name.png --vr --demo --no-toast $extra" } 60
    } finally { @('FVR_FXTIME') + @($hooks.Keys) | ForEach-Object { Remove-Item "env:$_" } }
}
foreach ($shot in $shots) { Invoke-Shot $shot }

if (-not $Log) {
    $Log = Get-ChildItem "$env:USERPROFILE\AppData\LocalLow\VRChat\VRChat\output_log_*.txt" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime | Select-Object -Last 1 -ExpandProperty FullName
}
if ($Log) {
    Copy-Item $Log "$work\vrchat.txt" -Force
    Invoke-Sides 'add-ons' { param($s) "--test-addons $work\vrchat.txt" } 300
    foreach ($s in $sides) { # (without each line's time)
        $text = [IO.File]::ReadAllLines("$work\bin_$s\fvr_addon_test.log") -replace '^\d\d:\d\d:\d\d\.\d{3} ', ''
        [IO.File]::WriteAllLines("$work\$s\addons.txt", [string[]]$text)
    }
} else { Write-Host 'No VRChat log found: add-ons not checked (give one with -Log).' }

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class PanelCompare {
    static int[] Pixels(string file, out int w, out int h) {
        using (var b = new Bitmap(file)) {
            w = b.Width; h = b.Height;
            var d = b.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            var p = new int[w * h]; Marshal.Copy(d.Scan0, p, 0, p.Length); b.UnlockBits(d); return p;
        }
    }
    // The box around every pixel that differs, outside `skip`. Empty: the same.
    public static Rectangle Differ(string one, string two, Rectangle skip) {
        int w, h, w2, h2; var a = Pixels(one, out w, out h); var b = Pixels(two, out w2, out h2);
        if (w != w2 || h != h2) return new Rectangle(0, 0, Math.Max(w, w2), Math.Max(h, h2));
        int l = w, t = h, r = -1, m = -1;
        for (int i = 0; i < a.Length; ++i) if (a[i] != b[i]) {
            int x = i % w, y = i / w; if (skip.Contains(x, y)) continue;
            l = Math.Min(l, x); r = Math.Max(r, x); t = Math.Min(t, y); m = Math.Max(m, y);
        }
        return r < 0 ? Rectangle.Empty : Rectangle.FromLTRB(l, t, r + 1, m + 1);
    }
}
'@
$none = [Drawing.Rectangle]::Empty
$same = 0
$names = $sides | ForEach-Object { Get-ChildItem "$work\$_" -File } | Select-Object -ExpandProperty Name -Unique | Sort-Object
foreach ($n in $names) {
    $old, $again, $new = $sides | ForEach-Object { "$work\$_\$n" }
    if (-not ((Test-Path $old) -and (Test-Path $again) -and (Test-Path $new))) { $failed += "${n}: not drawn by every panel"; continue }
    if ($n -like '*.txt') {
        if ((Get-FileHash $old).Hash -ne (Get-FileHash $new).Hash) { $failed += "${n}: the add-ons did something else" } else { ++$same }
        continue
    }
    $moving = $none
    for ($try = 0; $try -lt 6; ++$try) {
        if ($try) { Invoke-Shot ($shots | Where-Object { $_[0] -eq ($n -replace '(_.*)?\.png$', '') }) }
        $m = [PanelCompare]::Differ($old, $again, $none)
        if (-not $m.IsEmpty) {
            $m.Inflate(16, 16) # (it may reach a little further next time)
            $moving = if ($moving.IsEmpty) { $m } else { [Drawing.Rectangle]::Union($moving, $m) }
        }
        $d = [PanelCompare]::Differ($old, $new, $moving)
        if ($d.IsEmpty) { break }
    }
    if ($d.IsEmpty) { ++$same } else { $failed += "${n}: differs in $($d.Width) x $($d.Height) pixels at $($d.X), $($d.Y)" }
}
if (-not $names) { $failed += 'nothing was drawn' }
$sides | ForEach-Object { Remove-Item "$work\bin_$_" -Recurse -Force -Confirm:$false }

Write-Host "$same of $(@($names).Count) the same."
if ($failed) {
    $failed | ForEach-Object { Write-Host "  $_" }
    Write-Host "Look at them side by side: $work\old and $work\new"
    exit 1
}
