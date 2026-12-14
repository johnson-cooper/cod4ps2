# Run only against a disposable staging directory under build/shots.
# SPDX-License-Identifier: GPL-3.0-only
param([Parameter(Mandatory)][string]$Stage, [Parameter(Mandatory)][string]$Variant,
      [string[]]$Maps, [ValidateRange(1,3600)][int]$Warmup = 16,
      [ValidateRange(1,1200)][int]$Frames = 60, [ValidateSet('fixed','adaptive','turn','replay')][string]$Mode = 'fixed',
      [int]$TimeoutSeconds = 150, [string]$Pose, [string]$ReplayFile)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\build\shots").Path
$stage = (Resolve-Path $Stage).Path
if (!$stage.StartsWith("$root\",[StringComparison]::OrdinalIgnoreCase) -or $Variant -notmatch '^[a-zA-Z0-9_-]+$') {
    throw 'Use a disposable directory inside build/shots and a simple variant name.'
}
$data = "$stage\cod4ps2"
$elf = (Resolve-Path "$stage\$Variant.elf").Path
$d = if ($env:PCSX2_DIR) { $env:PCSX2_DIR } else { 'E:\PCSX2-MCP-v1.0.0-win64\PCSX2-MCP-v1.0.0-win64' }
foreach ($name in 'autojoin.txt','view.txt','map.txt','bench.txt','bench.out','shot00.tga','bench.trace','render.bin') {
    if (Test-Path "$data\$name") { throw "Use a clean staging area, found $name" }
}
if (!$Maps) { $Maps = (Get-ChildItem "$data\maps\mp_*.pak").BaseName }
if (!$Maps -or ($Pose -and $Maps.Count -ne 1)) { throw 'Supply one map for a custom pose.' }

if ($Mode -eq 'replay') {
    if (!$ReplayFile -or $Maps.Count -ne 1 -or $Pose) { throw 'Use one map and -ReplayFile for a replay. Omit -Pose.' }
    $ReplayFile = (Resolve-Path -LiteralPath $ReplayFile).Path
} elseif ($ReplayFile) { throw 'ReplayFile requires replay mode.' }

function Get-FirstSpawnPose([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ([Text.Encoding]::ASCII.GetString($bytes,0,4) -ne 'C4PK' -or [BitConverter]::ToUInt32($bytes,4) -ne 1) { throw 'Expected C4PK v1' }
    $strings = [BitConverter]::ToUInt32($bytes,16)
    for ($i=0; $i -lt [BitConverter]::ToUInt32($bytes,8); $i++) {
        $entry = 32 + $i*32
        $name = $strings + [BitConverter]::ToUInt32($bytes,$entry+8)
        if ([Text.Encoding]::ASCII.GetString($bytes,$name,11) -ne ("clp/spawns" + [char]0)) { continue }
        if ([BitConverter]::ToUInt32($bytes,$entry+16) -lt 28) { break }
        $offset = [BitConverter]::ToUInt32($bytes,$entry+12)
        $p = foreach ($n in 4,8,12,20) { [BitConverter]::ToSingle($bytes,$offset+$n) }
        $p[2] += 60
        return [string]::Format([cultureinfo]::InvariantCulture,'{0:F1} {1:F1} {2:F1} {3:F1} 0',[object[]]$p)
    }
    throw "No spawn found in $Path"
}

foreach ($map in $Maps) {
    if ($map -notmatch '^mp_[a-z0-9_]+$') { throw 'Invalid map name' }
    # Only an instance from this emulator folder blocks: another install may stay open.
    if (Get-Process pcsx2-qt -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$d\pcsx2-qt.exe" }) { throw 'This PCSX2 is already open.' }
    $camera = if ($Mode -eq 'replay') { '0 0 0 0 0' } elseif ($Pose) { $Pose } else { Get-FirstSpawnPose "$data\maps\$map.pak" }
    $out = "$stage\$Variant\$map"
    New-Item -ItemType Directory $out | Out-Null
    if ($Mode -eq 'replay') { Copy-Item -LiteralPath $ReplayFile -Destination "$data\render.bin" }
    Set-Content "$data\view.txt" $camera -Encoding ascii
    Set-Content "$data\map.txt" $map -Encoding ascii
    Set-Content "$data\bench.txt" "$Mode $Warmup $Frames" -Encoding ascii
    $process = $null
    try {
        $process = Start-Process "$d\pcsx2-qt.exe" -ArgumentList '-batch','-elf',('"' + $elf + '"'),'-fastboot' -WorkingDirectory $d -WindowStyle Hidden -PassThru
        $timer = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 400
            if ($Mode -eq 'replay' -and $timer.Elapsed.TotalSeconds -gt 3 -and
                (Select-String -Path "$d\logs\emulog.txt" -Pattern 'bench: (capture cancelled|aborted|.*failed)')) { throw "Replay aborted on $map" }
            if ($process.HasExited -or $timer.Elapsed.TotalSeconds -gt $TimeoutSeconds) { throw "No completed capture for $map" }
        } until ((Test-Path "$data\shot00.tga") -and (Test-Path "$data\bench.out"))
        Start-Sleep -Milliseconds 900
    } finally {
        if ($process -and !$process.HasExited) { Stop-Process -InputObject $process; $process.WaitForExit() }
        if (Test-Path "$d\logs\emulog.txt") { Copy-Item "$d\logs\emulog.txt" "$out\boot.log" }
        foreach ($file in 'view.txt','map.txt','bench.txt','bench.out','shot00.tga','bench.trace','render.bin') {
            if (Test-Path "$data\$file") { Move-Item -LiteralPath "$data\$file" -Destination $out }
        }
    }
    $result = Get-Content "$out\bench.out" -Raw
    if (!$result.StartsWith("map=$map ") -or $result -notmatch 'frame1_fails=' -or
        !(Select-String -Path "$out\boot.log" -Pattern 'shot: 1 of 1 saved') -or
        (Select-String -Path "$out\boot.log" -Pattern 'VU1 STOP|FATAL|EE path only')) { throw "Check $out" }
    "$Variant $map $camera"
}
