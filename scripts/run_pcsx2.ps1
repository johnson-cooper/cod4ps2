# Launch the ELF in the PCSX2-MCP build (path via $env:PCSX2_DIR or the default below).
param([string]$Elf = "$PSScriptRoot\..\build\bin\cod4ps2.elf")
$d = if ($env:PCSX2_DIR) { $env:PCSX2_DIR } else { 'E:\PCSX2-MCP-v1.0.0-win64\PCSX2-MCP-v1.0.0-win64' }
Start-Process "$d\pcsx2-qt.exe" -ArgumentList '-elf', (Resolve-Path $Elf), '-fastboot' -WorkingDirectory $d
