# Builds and runs the screenless test player (tests/network/headless_client.c) against a running cod4e-server.
#   powershell -NoProfile -File scripts\headless_client.ps1 [-Server 127.0.0.1] [-Seconds 60] [-Name headless] [-Hunt] [-Ahead] [-Lag ms]
param([string]$Server = '127.0.0.1', [int]$Seconds = 60, [string]$Name = 'headless', [switch]$Hunt, [switch]$Ahead, [int]$Lag = 0)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$vc = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force "$root\build\native\headless" | Out-Null
Set-Location $root
$cl = 'cl /nologo /std:c11 /O2 /W3 /D_WINSOCK_DEPRECATED_NO_WARNINGS /D_CRT_SECURE_NO_WARNINGS /Isrc tests\network\headless_client.c src\network\conn.c src\network\netchan.c src\network\oob.c src\network\session.c /Fobuild\native\headless\ /Fe:build\native\headless_client.exe ws2_32.lib'
& $env:ComSpec /c "`"$vc`" >nul 2>&1 && $cl"
if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
& "$root\build\native\headless_client.exe" $Server $Seconds $Name $(if ($Ahead) { 'hunt-ahead' } elseif ($Hunt) { 'hunt' } else { 'wander' }) $Lag
exit $LASTEXITCODE
