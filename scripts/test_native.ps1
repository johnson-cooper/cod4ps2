# Builds and runs the desktop tests of the portable C code (collision/clp, renderer/rms, filesystem/pak, core/crc32, sim/pm_stand, network) with MSVC.
# Needs build/data/maps/mp_shipment.{pak,points,rnd}: run cod4ps2-convert `collision`, `golden` and `render` first.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$vc = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force "$root\build\native\clp", "$root\build\native\rms", "$root\build\native\pm", "$root\build\native\net", "$root\build\native\conn", "$root\build\native\session", "$root\build\native\predict", "$root\build\native\master", "$root\build\native\cod4x", "$root\build\native\x4game", "$root\build\native\progress", "$root\build\native\strip", "$root\build\native\feel" | Out-Null
Set-Location $root
# /fp:strict: no contraction / fast-math, so float results match Rust's plain IEEE f32 arithmetic.
$cl1 = 'cl /nologo /std:c11 /O2 /fp:strict /W4 /Isrc tests\assets\test_clp.c src\collision\clp.c src\collision\clp_trace.c src\filesystem\pak.c src\core\crc32.c /Fobuild\native\clp\ /Fe:build\native\test_clp.exe'
$cl3 = 'cl /nologo /std:c11 /O2 /fp:strict /W4 /Isrc tests\assets\test_pm.c src\sim\pm_stand.c src\collision\clp.c src\collision\clp_trace.c src\filesystem\pak.c src\core\crc32.c /Fobuild\native\pm\ /Fe:build\native\test_pm.exe'
$cl4 = 'cl /nologo /std:c11 /O2 /W4 /Isrc tests\network\test_net.c src\network\netchan.c src\network\oob.c /Fobuild\native\net\ /Fe:build\native\test_net.exe'
$cl5 = 'cl /nologo /std:c11 /O2 /W4 /Isrc tests\network\test_conn.c src\network\conn.c src\network\netchan.c src\network\oob.c /Fobuild\native\conn\ /Fe:build\native\test_conn.exe'
$cl6 = 'cl /nologo /std:c11 /O2 /W4 /Isrc tests\network\test_session.c src\network\session.c /Fobuild\native\session\ /Fe:build\native\test_session.exe'
$cl7 = 'cl /nologo /std:c11 /O2 /fp:strict /W4 /Isrc tests\assets\test_predict.c src\sim\predict.c src\sim\pm_stand.c src\collision\clp.c src\collision\clp_trace.c src\filesystem\pak.c src\core\crc32.c /Fobuild\native\predict\ /Fe:build\native\test_predict.exe'
$cl8 = 'cl /nologo /std:c11 /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\network\test_master.c src\network\master_parse.c src\ui\profile.c src\core\controls.c /Fobuild\native\master\ /Fe:build\native\test_master.exe'
$cl2 = 'cl /nologo /std:c11 /O2 /fp:strict /W4 /Isrc tests\assets\test_rms.c src\renderer\rms.c src\filesystem\pak.c src\core\crc32.c /Fobuild\native\rms\ /Fe:build\native\test_rms.exe'
$cl9 = 'cl /nologo /std:c11 /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\network\test_cod4x.c src\network\cod4x.c src\network\x4game.c src\network\session.c src\network\aes128.c src\network\huffman.c src\network\oob.c /Fobuild\native\cod4x\ /Fe:build\native\test_cod4x.exe'
$cl10 = 'cl /nologo /std:c11 /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\network\test_x4game.c src\network\x4game.c src\network\session.c src\network\aes128.c src\network\huffman.c /Fobuild\native\x4game\ /Fe:build\native\test_x4game.exe'
$cl11 = 'cl /nologo /std:c11 /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\network\test_progress.c src\ui\progress.c src\ui\profile.c /Fobuild\native\progress\ /Fe:build\native\test_progress.exe'
$cl12 = 'cl /nologo /std:c11 /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\assets\test_strip.c src\renderer\strip.c src\renderer\rms.c src\filesystem\pak.c src\core\crc32.c /Fobuild\native\strip\ /Fe:build\native\test_strip.exe'
$cl13 = 'cl /nologo /std:c11 /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\assets\test_viewfeel.c src\sim\viewfeel.c /Fobuild\native\feel\ /Fe:build\native\test_viewfeel.exe'
$cl14 = 'cl /nologo /std:c11 /O2 /W4 /Isrc tests\assets\test_frame.c /Fobuild\native\test_frame.obj /Fe:build\native\test_frame.exe'
& $env:ComSpec /c "`"$vc`" >nul 2>&1 && $cl1 && $cl2 && $cl3 && $cl4 && $cl5 && $cl6 && $cl7 && $cl8 && $cl9 && $cl10 && $cl11 && $cl12 && $cl13 && $cl14"
if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
& "$root\build\native\test_frame.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_clp.exe" "$root\build\data\maps\mp_shipment.pak" "$root\build\data\maps\mp_shipment.points" "$root\build\data\maps\mp_shipment.traces"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_pm.exe" "$root\build\data\maps\mp_shipment.pak"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_predict.exe" "$root\build\data\maps\mp_shipment.pak"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_net.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_conn.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_session.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_master.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_cod4x.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_x4game.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_progress.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_strip.exe" "$root\build\data\maps\mp_shipment.rnd"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_viewfeel.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$root\build\native\test_rms.exe" "$root\build\data\maps\mp_shipment.rnd" 465 23222 15333
exit $LASTEXITCODE
