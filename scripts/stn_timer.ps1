# Survive the Night (VRChat world) day/night timer, shown over the VRChat desktop window.
# Test tool for working out the timing before it becomes an add-on (not part of FragmentsVR).
#
# Schedule (from the logs, 2026-12-07/08, "New Monster Update"): a day starts at hh:03:28 and hh:33:28
# wall-clock time and lasts 13:48; night starts at hh:17:16 / hh:47:16 and lasts 16:12.
# Game clock guess: 24 game hours per 30 min (0.8 game min per s), night starts at 18:00.
# It also follows the newest VRChat log and shows how far "Start Night" / "Start Day" /
# "Spawning treasure" landed from the schedule.
#
#   powershell -ExecutionPolicy Bypass -File scripts\stn_timer.ps1 [-OffsetSeconds N] [-NightStartsAt 18]
# Click-through; quit from its tray icon (right-click > Exit).
param(
    [double]$OffsetSeconds = 0,   # + = the game's phases come later than the schedule
    [double]$NightStartsAt = 18   # game hour when night starts
)

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class StnWin {
    [DllImport("user32.dll")] public static extern int GetWindowLong(IntPtr h, int i);
    [DllImport("user32.dll")] public static extern int SetWindowLong(IntPtr h, int i, int v);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[void][StnWin]::SetProcessDPIAware()

$anchor = Get-Date '2026-12-08 01:03:28' # a day start seen in the log
$period = 1800.0
$dayLen = 828.0
$rate = 1440.0 / $period                 # game minutes per real second

function Get-Phase([datetime]$t) {
    $s = (($t - $anchor).TotalSeconds - $OffsetSeconds) % $period
    if ($s -lt 0) { $s += $period }
    $night = $s -ge $dayLen
    $left = if ($night) { $period - $s } else { $dayLen - $s }
    $gameMin = ($NightStartsAt * 60 + ($s - $dayLen) * $rate) % 1440
    if ($gameMin -lt 0) { $gameMin += 1440 }
    [pscustomobject]@{ Night = $night; Left = $left; GameMin = $gameMin; Into = $s }
}

# How far a phase line in the log is from the schedule (seconds, + = later than scheduled).
function Get-Drift([datetime]$t, [double]$phaseStart) {
    $s = (($t - $anchor).TotalSeconds - $OffsetSeconds - $phaseStart) % $period
    if ($s -lt 0) { $s += $period }
    if ($s -gt $period / 2) { $s -= $period }
    [math]::Round($s)
}

# --- window
$form = New-Object Windows.Forms.Form
$form.FormBorderStyle = 'None'
$form.TopMost = $true
$form.ShowInTaskbar = $false
$form.StartPosition = 'Manual'
$form.BackColor = [Drawing.Color]::FromArgb(22, 20, 30)
$form.Opacity = 0.88
$form.Size = New-Object Drawing.Size(330, 116)

function New-Label($y, $size, $bold) {
    $l = New-Object Windows.Forms.Label
    $l.AutoSize = $false
    $l.Location = New-Object Drawing.Point(12, $y)
    $l.Size = New-Object Drawing.Size(310, ($size * 2))
    $l.Font = New-Object Drawing.Font('Segoe UI', $size, $(if ($bold) { [Drawing.FontStyle]::Bold } else { [Drawing.FontStyle]::Regular }))
    $l.ForeColor = [Drawing.Color]::White
    $l.BackColor = [Drawing.Color]::Transparent
    $form.Controls.Add($l)
    $l
}
$big = New-Label 4 17 $true
$mid = New-Label 40 10 $false
$monsters = New-Label 64 10 $true
$monsters.ForeColor = [Drawing.Color]::FromArgb(255, 61, 127)
$small = New-Label 90 8.5 $false
$small.ForeColor = [Drawing.Color]::FromArgb(185, 180, 205)

# Monster signs per night (key = that night's start, HH:mm:ss). Every night has 1 or 2 monsters.
#   Uncanny: any [UncannyMonster] mode change (e.g. "ROAM -> LEAVE" at dawn), or its position sync
#            with a state other than 3 (gone). Dec 7: on nights without Uncanny it logged nothing.
#   Lanky:   [Monster] GrabRagdoll / DropRagdoll (when it grabs someone; roars aren't logged).
$script:signs = @{}
function Get-NightKey([datetime]$t) {
    $s = (($t - $anchor).TotalSeconds - $OffsetSeconds) % $period
    if ($s -lt 0) { $s += $period }
    $start = if ($s -ge $dayLen) { $t.AddSeconds(-($s - $dayLen)) } else { $t.AddSeconds(-$s - ($period - $dayLen)) } # (day: the night that just ended)
    $start.AddMilliseconds(500).ToString('HH:mm:ss') # (round: "now" has milliseconds)
}
function Add-Sign([datetime]$t, [string]$who) {
    $k = Get-NightKey $t
    if (-not $script:signs[$k]) { $script:signs[$k] = @{} }
    if (-not $script:signs[$k][$who]) { $script:signs[$k][$who] = $t }
}
function Get-SignText([string]$k) {
    $n = $script:signs[$k]
    if (-not $n -or $n.Count -eq 0) { return $null }
    ($n.GetEnumerator() | Sort-Object Value | ForEach-Object { '{0} ({1:HH:mm})' -f $_.Key, $_.Value }) -join ' + '
}

$tray = New-Object Windows.Forms.NotifyIcon
$tray.Icon = [Drawing.SystemIcons]::Information
$tray.Text = 'Survive the Night timer'
$menu = New-Object Windows.Forms.ContextMenu
[void]$menu.MenuItems.Add('Exit', { $form.Close() })
$tray.ContextMenu = $menu
$tray.Visible = $true

$form.Add_Shown({
    # click-through, never takes focus, no alt-tab entry
    $ex = [StnWin]::GetWindowLong($form.Handle, -20)
    [void][StnWin]::SetWindowLong($form.Handle, -20, ($ex -bor 0x80000 -bor 0x20 -bor 0x80 -bor 0x08000000))
})

# --- log follow
$logDir = Join-Path $env:USERPROFILE 'AppData\LocalLow\VRChat\VRChat'
$script:logFile = $null
$script:logPos = 0
$script:joinedAt = [datetime]::MinValue
$script:lastSync = 'log: waiting for a day/night line'
$script:nextLogCheck = [datetime]::MinValue

function Read-Log {
    if ((Get-Date) -ge $script:nextLogCheck) {
        $script:nextLogCheck = (Get-Date).AddSeconds(5)
        $newest = Get-ChildItem $logDir -Filter 'output_log_*.txt' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if ($newest -and $newest.FullName -ne $script:logFile) {
            $script:logFile = $newest.FullName
            $script:logPos = 0 # (the whole log: earlier monster signs tonight count too)
            $script:signs = @{}
        }
    }
    if (-not $script:logFile) { return }
    try {
        $fs = [IO.File]::Open($script:logFile, 'Open', 'Read', 'ReadWrite, Delete')
        try {
            if ($fs.Length -lt $script:logPos) { $script:logPos = 0 }
            if ($fs.Length -eq $script:logPos) { return }
            [void]$fs.Seek($script:logPos, 'Begin')
            $sr = New-Object IO.StreamReader($fs)
            $text = $sr.ReadToEnd()
            $cut = $text.LastIndexOf("`n")
            if ($cut -lt 0) { return }
            $script:logPos += [Text.Encoding]::UTF8.GetByteCount($text.Substring(0, $cut + 1))
            foreach ($line in $text.Substring(0, $cut).Split("`n")) {
                if ($line -notmatch '^(\d{4}\.\d\d\.\d\d \d\d:\d\d:\d\d) .*?-  (.*?)\s*$') { continue }
                $t = [datetime]::ParseExact($Matches[1], 'yyyy.MM.dd HH:mm:ss', $null)
                $msg = $Matches[2]
                if ($msg -like '`[Behaviour`] Entering Room:*') { $script:joinedAt = $t; continue }
                if ($msg -match '^\[UncannyMonster\] (\S.* -> \S.*)$' -and $msg -notmatch 'Ownership') { Add-Sign $t 'Uncanny'; continue }
                if ($msg -match '^\[UncannyMonster\] (Received sync|Sending pulse).*state ([012]),') { Add-Sign $t 'Uncanny'; continue }
                if ($msg -match '^\[Monster\] (GrabRagdoll|DropRagdoll)') { Add-Sign $t 'Lanky'; continue }
                $what = $null; $start = 0
                if ($msg -eq 'Start Night') { $what = 'Start Night'; $start = $dayLen }
                elseif ($msg -eq 'Start Day') { $what = 'Start Day' }
                elseif ($msg -eq '[GameManager] Spawning treasure' -and ($t - $script:joinedAt).TotalSeconds -gt 30) { $what = 'treasure' }
                if ($what) {
                    $d = Get-Drift $t $start
                    $script:lastSync = 'log: {0} at {1:HH:mm:ss}, {2} vs schedule' -f $what, $t, $(if ($d -eq 0) { 'on time' } else { '{0:+0;-0} s' -f $d })
                }
            }
        } finally { $fs.Dispose() }
    } catch { }
}

# --- tick
$timer = New-Object Windows.Forms.Timer
$timer.Interval = 250
$timer.Add_Tick({
    $now = Get-Date
    $p = Get-Phase $now
    $left = [TimeSpan]::FromSeconds([math]::Ceiling($p.Left))
    # Game clock: 0.8 game min per real s, night starts at ~19:20 (user readings 2026-12-08:
    # 01:42 at 01:25:14 and 02:22 at 01:26:04 real; the 1-per-second guess was 10 min off).
    $intoNight = $p.Into - $dayLen
    $clockB = [TimeSpan]::FromMinutes([math]::Floor(((1159.6 + $intoNight * 0.8) % 1440 + 1440) % 1440))
    $next = $now.AddSeconds($p.Left + 0.5)
    if ($p.Night) {
        $big.Text = 'NIGHT  {0:mm\:ss} left' -f $left
        $big.ForeColor = [Drawing.Color]::FromArgb(143, 155, 255)
        $mid.Text = 'game clock {0:hh\:mm}    dawn at {1:HH:mm:ss}' -f $clockB, $next
    } else {
        $big.Text = 'DAY  {0:mm\:ss} left' -f $left
        $big.ForeColor = [Drawing.Color]::FromArgb(166, 230, 0)
        $mid.Text = 'game clock {0:hh\:mm}    night at {1:HH:mm:ss}' -f $clockB, $next
    }
    Read-Log
    $small.Text = $script:lastSync
    $sign = Get-SignText (Get-NightKey $now)
    $monsters.Text = if ($p.Night) {
        if ($sign) { "out tonight: $sign" } else { 'out tonight: no sign yet (Uncanny is quiet)' }
    } else {
        if ($sign) { "last night: $sign" } else { 'last night: no monster sign in the log' }
    }

    # top-center of the VRChat window (or the screen)
    $vrc = Get-Process VRChat -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    $r = New-Object StnWin+RECT
    if ($vrc -and -not [StnWin]::IsIconic($vrc.MainWindowHandle) -and [StnWin]::GetWindowRect($vrc.MainWindowHandle, [ref]$r)) {
        $x = [int](($r.L + $r.R) / 2 - $form.Width / 2); $y = $r.T + 48
    } else {
        $wa = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
        $x = [int]($wa.Left + $wa.Width / 2 - $form.Width / 2); $y = $wa.Top + 48
    }
    if ($form.Left -ne $x -or $form.Top -ne $y) { $form.Location = New-Object Drawing.Point($x, $y) }
})
$timer.Start()
$form.Add_FormClosed({ $tray.Visible = $false; $tray.Dispose() })
[Windows.Forms.Application]::Run($form)
