# Rebuilds addons\store.json, the list the panel's add-on store reads from GitHub (main branch), from the
# add-ons in addons\*.lua: name, version and description come from each script's `addon` table, and the
# SHA-256 is of the file as published (LF line endings). Run it after changing an add-on, then commit and push both.
# Usage: .\scripts\make_store.ps1 [-Exclude name.lua,...]
param([string[]]$Exclude = @())

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'addons'
$entries = @()
foreach ($f in Get-ChildItem $dir -Filter *.lua | Sort-Object Name) {
    if ($Exclude -contains $f.Name) { continue }
    $bytes = [IO.File]::ReadAllBytes($f.FullName)
    $text = [Text.Encoding]::UTF8.GetString($bytes) -replace "`r`n", "`n"
    $sha = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($text))).Replace('-', '').ToLower()
    $head = [regex]::Match($text, '(?s)\baddon\s*=\s*\{(.*?)\n\}')
    if (-not $head.Success) { throw "$($f.Name): no addon table found" }
    $body = $head.Groups[1].Value
    $name = [regex]::Match($body, '\bname\s*=\s*"([^"]*)"').Groups[1].Value
    $version = [regex]::Match($body, '\bversion\s*=\s*"([^"]*)"').Groups[1].Value
    $d = [regex]::Match($body, '(?s)\bdescription\s*=(.*?)(?=\n\s*\w+\s*=|\z)').Groups[1].Value
    $desc = -join ([regex]::Matches($d, '"([^"]*)"') | ForEach-Object { $_.Groups[1].Value })
    if (-not $name) { throw "$($f.Name): no name" }
    $entries += [ordered]@{ file = $f.Name; name = $name; version = $version; description = $desc; sha256 = $sha }
}
$json = [ordered]@{ addons = $entries } | ConvertTo-Json -Depth 4
[IO.File]::WriteAllText((Join-Path $dir 'store.json'), (($json -replace "`r`n", "`n") + "`n"), (New-Object Text.UTF8Encoding($false)))
"{0} add-ons -> addons\store.json" -f $entries.Count
