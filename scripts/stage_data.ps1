# Copies the converter output next to the ELF so PCSX2's host: filesystem can find it (the fs root is the ELF directory).
$root = (Resolve-Path "$PSScriptRoot\..").Path
$dst = "$root\build\bin\cod4ps2\maps"
New-Item -ItemType Directory -Force $dst | Out-Null
Copy-Item "$root\build\data\maps\*" $dst -Force
Get-ChildItem $dst | Select-Object Name, Length
if (Test-Path "$root\build\data\weapons.tbl") { Copy-Item "$root\build\data\weapons.tbl" "$root\build\bin\cod4ps2\weapons.tbl" -Force }
if (Test-Path "$root\build\data\wfeel.tbl") { Copy-Item "$root\build\data\wfeel.tbl" "$root\build\bin\cod4ps2\wfeel.tbl" -Force }
if (Test-Path "$root\build\data\wkick.tbl") { Copy-Item "$root\build\data\wkick.tbl" "$root\build\bin\cod4ps2\wkick.tbl" -Force }
if (Test-Path "$root\build\data\weapons.nam") { Copy-Item "$root\build\data\weapons.nam" "$root\build\bin\cod4ps2" -Force }

# Further converted levels (build/data/<name>/<map>.{pak,points,rnd}) are staged beside Shipment; the client loads the one the server is on.
Get-ChildItem "$root\build\data" -Directory | Where-Object { $_.Name -ne "maps" -and $_.Name -ne "alt" } | ForEach-Object { Get-ChildItem $_.FullName -Include *.pak,*.points,*.rnd -File -Recurse | Copy-Item -Destination $dst -Force }

# First-person weapon meshes (cod4ps2-convert viewmodels).
if (Test-Path "$root\build\data\viewmodels") {
    New-Item -ItemType Directory -Force "$root\build\bin\cod4ps2\vm" | Out-Null
    Copy-Item "$root\build\data\viewmodels\*.vmd" "$root\build\bin\cod4ps2\vm" -Force
}

# Third-person player bodies, one file per map (cod4ps2-convert players --map NAME).
if (Test-Path "$root\build\data\players") {
    New-Item -ItemType Directory -Force "$root\build\bin\cod4ps2\pl" | Out-Null
    Copy-Item "$root\build\data\players\*.plm" "$root\build\bin\cod4ps2\pl" -Force
}

# Weapon sounds (cod4ps2-convert sounds).
if (Test-Path "$root\build\data\sounds") {
    New-Item -ItemType Directory -Force "$root\build\bin\cod4ps2\snd" | Out-Null
    Copy-Item "$root\build\data\sounds\*.adp" "$root\build\bin\cod4ps2\snd" -Force
}
# Byte frequencies of CoD4x message compression (cod4ps2-convert netfreq).
if (Test-Path "$root\build\data\netfreq.tbl") { Copy-Item "$root\build\data\netfreq.tbl" "$root\build\bin\cod4ps2" -Force }
# Snapshot field tables (cod4ps2-convert netfields).
if (Test-Path "$root\build\data\netfields.tbl") { Copy-Item "$root\build\data\netfields.tbl" "$root\build\bin\cod4ps2" -Force }
# Create a Class items (cod4ps2-convert classes).
if (Test-Path "$root\build\data\classes.tbl") { Copy-Item "$root\build\data\classes.tbl" "$root\build\bin\cod4ps2" -Force }
