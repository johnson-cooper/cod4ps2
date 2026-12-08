# Restarts PCSX2 with the ELF, waits, and saves screenshots of its window (default: build/shots, which is git-ignored).
param([int]$WaitSeconds = 14, [int]$Shots = 1, [string]$Prefix = 'cap', [string]$OutDir = "$PSScriptRoot\..\build\shots")
$ErrorActionPreference = 'Stop'
$d = if ($env:PCSX2_DIR) { $env:PCSX2_DIR } else { 'E:\PCSX2-MCP-v1.0.0-win64\PCSX2-MCP-v1.0.0-win64' }
Get-Process pcsx2-qt -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 1
Remove-Item "$d\logs\emulog.txt" -ErrorAction SilentlyContinue
& "$PSScriptRoot\run_pcsx2.ps1"
Start-Sleep $WaitSeconds
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public class CapWin { [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r); [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
 [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L,T,R,B; } }
'@
$p = Get-Process pcsx2-qt | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
[CapWin]::SetForegroundWindow($p.MainWindowHandle) | Out-Null
Start-Sleep 1
$r = New-Object CapWin+RECT
[CapWin]::GetWindowRect($p.MainWindowHandle, [ref]$r) | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
foreach ($i in 1..$Shots) {
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
    $bmp.Save("$OutDir\${Prefix}_$i.png")
    $g.Dispose(); $bmp.Dispose()
    if ($i -lt $Shots) { Start-Sleep 3 }
}
Select-String -Path "$d\logs\emulog.txt" -Pattern 'render:|scene:|world:|golden:|frame |FATAL' | Select-Object -Last 12 | ForEach-Object { $_.Line }
