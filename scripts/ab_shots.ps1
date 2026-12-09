# Boots an ELF once per pose in PCSX2 and collects the in-game framebuffer capture (cod4ps2/shot00.tga) for each.
# Usage: ab_shots.ps1 -Elf build\bin\base.elf -OutDir build\shots\base -Poses build\poses.txt [-Map mp_crossfire] [-WaitSeconds 40]
# poses.txt: one "x y z yaw pitch" per line (the client prints "pose N: ..." lines for the first spawns). Output stays in build/ (git-ignored).
param([Parameter(Mandatory)][string]$Elf, [Parameter(Mandatory)][string]$OutDir, [Parameter(Mandatory)][string]$Poses,
      [string]$Map = 'mp_crossfire', [int]$WaitSeconds = 40)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path "$PSScriptRoot\.."
$elfp = Resolve-Path $Elf
$data = Join-Path (Split-Path $elfp) 'cod4ps2'
$d = if ($env:PCSX2_DIR) { $env:PCSX2_DIR } else { 'E:\PCSX2-MCP-v1.0.0-win64\PCSX2-MCP-v1.0.0-win64' }
New-Item -ItemType Directory -Force $OutDir | Out-Null
Set-Content -Path "$data\map.txt" -Value $Map
$i = 0
foreach ($line in Get-Content $Poses) {
    if (-not $line.Trim()) { continue }
    Get-Process pcsx2-qt -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep 2
    Remove-Item "$data\shot00.tga" -ErrorAction SilentlyContinue
    Set-Content "$data\view.txt" $line
    & "$PSScriptRoot\run_pcsx2.ps1" -Elf $elfp
    $t0 = Get-Date
    while (((Get-Date) - $t0).TotalSeconds -lt $WaitSeconds -and -not (Test-Path "$data\shot00.tga")) { Start-Sleep 1 }
    Start-Sleep 2
    if (Test-Path "$data\shot00.tga") { Copy-Item "$data\shot00.tga" ("{0}\shot{1:D2}.tga" -f $OutDir, $i); "pose ${i}: saved" } else { "pose ${i}: NO CAPTURE" }
    $i++
}
Get-Process pcsx2-qt -ErrorAction SilentlyContinue | Stop-Process -Force
Remove-Item "$data\view.txt" -ErrorAction SilentlyContinue
