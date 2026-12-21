# Pictures of the panel for checking a change: "name;page;args;ENV=val,ENV=val|..." -> build\shots\out\<name>_wrist.png etc.
# Runs a copy of the built panel (build\shots\run), so the installed one and SteamVR are untouched. Example:
#   powershell -File scripts\shots.ps1 "city;7;;FVR_SHOT_CLOCK=18:40|hills;7;--lyrics;FVR_SHOT_HILLS=1,FVR_SHOT_SIZE=2"
# Envs: see Testing and gotchas in the project notes (FVR_SHOT_*, FVR_CHAOS_T=<seconds> for animation frames).
param([string]$Spec)
$sp = Join-Path $PSScriptRoot '..\build\shots'; $run = "$sp\run"
robocopy (Join-Path $PSScriptRoot '..\driver_package\fragments\bin\win64') $run /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
New-Item -ItemType Directory -Force "$sp\out" | Out-Null
foreach ($j in $Spec.Split('|')) {
    $f = $j.Split(';'); $envs = @(); if ($f.Count -gt 3 -and $f[3]) { $envs = $f[3].Split(',') }
    foreach ($e in $envs) { $k, $v = $e.Split('=', 2); [Environment]::SetEnvironmentVariable($k, $v) }
    Start-Process "$run\fvr_settings.exe" -ArgumentList "--screenshot $sp\out\$($f[0]).png --vr --demo --no-toast --page $($f[1]) $($f[2])" -Wait
    foreach ($e in $envs) { [Environment]::SetEnvironmentVariable($e.Split('=', 2)[0], $null) }
}
