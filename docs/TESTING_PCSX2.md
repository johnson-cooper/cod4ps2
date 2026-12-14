# Testing against cod4e-server in PCSX2

## 2026-12-13 automated sweep

Use [the isolated map runner](HARDWARE_BENCHMARKS.md#local-sweep) for matched timings and [the strict RGB gate](PC_VISUAL_PARITY.md). The runner checks for an existing emulator, starts one process per map and closes only its own process.

Everything here is PCSX2 only. No hardware result exists.

## 1. Build and stage the data

From the repo root:

```powershell
ps2build build
```

```powershell
powershell -ExecutionPolicy Bypass -File scripts\stage_data.ps1
```

For the first-person weapon and its sounds, convert both once before staging (view model and player files made before the muzzle-flash change are rejected, so convert them again):

```powershell
.\build\rust-target\release\cod4ps2-convert.exe viewmodels --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
.\build\rust-target\release\cod4ps2-convert.exe sounds --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
.\build\rust-target\release\cod4ps2-convert.exe classes --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
```

For CoD4x servers, also convert the message compression table and the field tables once (both are read from your `iw3mp.exe`), and run `weapons` again so that `weapons.nam` is written:

```powershell
.\build\rust-target\release\cod4ps2-convert.exe netfreq --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
.\build\rust-target\release\cod4ps2-convert.exe netfields --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
.\build\rust-target\release\cod4ps2-convert.exe hud --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
Copy-Item build\data\ui.hud build\bin\cod4ps2\ui.hud
.\build\rust-target\release\cod4ps2-convert.exe weapons --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
```

`viewmodels` writes the camouflages (`w<index>_c<n>.vmc`) beside the weapons; both go in `build\bin\cod4ps2\vm\`. After updating, rerun `viewmodels`, `netfields` and `hud` and copy their files.

Other players need one file per map (without it they are red markers):

```powershell
.\build\rust-target\release\cod4ps2-convert.exe players --map mp_shipment --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"
```

Staging needs converted maps in `build\data` (see `ASSET_FORMAT.md` and `cod4ps2-convert`). The staged files are made from your CoD4 install: never commit or share them.

## 2. Tell the client where the server is

`build\bin\cod4ps2\server.txt` holds one line, your PC's LAN IPv4 address (from `ipconfig`) and the port:

```
192.168.x.x:28960
```

## 3. Set up PCSX2 (once)

- Settings > Network & HDD: enable Ethernet, device type **Sockets**. PCAP Bridged was not what these tests used.
- The host filesystem must be on (`HostFs = true` in `PCSX2.ini`), so the ELF can read its files.
- Settings > Controllers: bind port 1 to your pad. For keyboard testing, do not bind Space (PCSX2 pause) or Escape (PCSX2 menu).

## 4. Start the server

`sv_pure 0` is required. Without it the server refuses the client with "Unpure client detected". Change the install path if yours differs.

```powershell
.\build\rust-target-server\release\cod4e-server.exe --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4" +set sv_pure 0 +set bot_count 2 +map mp_shipment
```

Use `bot_count 2` or more: with 0 the match stays in its waiting state and firing does nothing.
If Windows Firewall asks about the server, allow it on private networks if you want the client to reach it.

## 5. Start the client

```powershell
powershell -ExecutionPolicy Bypass -File scripts\run_pcsx2.ps1
```

`run_pcsx2.ps1` uses `$env:PCSX2_DIR`, or its built-in default folder.

The client opens the main menu. Choose FIND GAME and then MY SERVER (SERVER.TXT), the top row. It picks a team by itself, then opens CHOOSE CLASS: pick one with X to spawn. (If `build\bin\cod4ps2\autojoin.txt` exists, it joins `server.txt` without the main menu.) On Shipment this takes under a minute; other maps can take about two, because the server sends its settings slowly. The client loads whichever map the server is on.

If you restart the client, restart the server too (a stale slot can time out the new connection).

The server browser lists `server.txt` and the servers you have joined (`cod4ps2/servers.txt`, written by the program; SQUARE refreshes, TRIANGLE twice removes). Add a new server with CONNECT TO IP. Playing on a CoD4x server needs `sv_noauth 1` and `sv_pure 0` there; otherwise the join screen stays up and says so. This needs `netfreq.tbl`, `netfields.tbl` and `weapons.nam` (step 1).

CONNECT TO IP in the main menu takes a typed address instead (D-pad and X to type, SQUARE deletes, START connects, O goes back).

To try CoD4x, run a CoD4x 21.3 dedicated server on your PC with its LAN address and these two settings, then connect to it:

```powershell
.\cod4x18_dedrun.exe +set dedicated 1 +set net_ip 10.0.0.2 +set net_port 28961 +set sv_noauth 1 +set sv_pure 0 +map mp_shipment
```

If a host does not let you edit the startup command, `sv_noauth` can instead be set from a file: create `main/default_mp_controls.cfg` containing the one line `set sv_noauth "1"`. The server runs that name during startup, before `sv_noauth` is registered (`server.cfg` runs too late). It replaces the stock key bindings, which a dedicated server does not use. Checked with CoD4x 21.3 on Windows only; the console prints "Running without client authentication" when it took.

Replace `10.0.0.2` with your PC's LAN address. `sv_noauth 1` lets unofficial clients in, so keep such a server private.

## Controls

| Pad | Action |
|---|---|
| Left stick / right stick | move / look |
| R2 | fire |
| R1 | frag grenade (hold to cook, release to throw) |
| L1 | special grenade (smoke, flash or stun, by class) |
| d-pad | action slots as the server sets them: night vision, grenade launcher, equipment, killstreaks |
| L2 | aim down sights |
| Cross | jump; when crouched or prone, stand up |
| Circle (tap) | crouch, tap again to stand |
| Circle (hold) | prone |
| Start | pause menu (in a game; classes are edited from the main menu only) |
| Select (hold) | scoreboard |
| Square | reload; hold to use (plant, defuse) |
| Triangle | switch weapon |
| L3 / R3 | sprint / melee |

## What to check

- Turn on OPTIONS > DEBUG OVERLAY, then check: `PAD OK ANALOG`, `NET ... CONNECTED`, rising `SNAP` count, `BAD 0`.
- Map memory: `MAP used/total ... FAIL 0`, and `VU1 BATCHES` above 0.
- Sticks: no drift at rest, full speed at full deflection. On a CoD4x server the left stick works like four keys: eight directions, always full speed.
- Circle: the overlay `EYE` value reads 60 standing, 40 crouched, 11 prone.
- Holding Select lists every player with score, kills, deaths, assists and ping.
- With `cod4ps2/ui.hud` present (`cod4ps2-convert hud`, above) the HUD and class screens use the original fonts, icons and weapon pictures; without it they fall back to plain text and nothing is locked.
- Kills are listed top left; being shot shows a red square towards the shooter. On a CoD4x server both lists need a `netfields.tbl` made by the current converter (an older file is refused: run the `netfields` command of step 1 again).
- On a CoD4x server the log prints, every 10 s, `cod4x: N updates in M ms, D deltas, X missed, ...`: about 20 a second, nearly all deltas and none missed is healthy.
- Hitting an enemy shows a four-stroke hitmarker around the crosshair. Team mates have their names in green above their heads; shots at them do nothing.
- Barrels, car wrecks, crates, furniture, trees and other props with collision are in the map (the emulator log prints `scene: N props, M models`).
- Stopping the server shows "CONNECTING TO SERVER..." after about 15 s; start it again and the client rejoins by itself.
- The held weapon and hands are visible, change with Triangle, move to the sights with L2, kick when firing and play the reload animation.
- Fire and reload are audible, and change with the weapon. (Only the log lines `audio: play fire/reload` have been checked so far.)
- Other players are soldiers, not red squares; they run, crouch, fall and lie where they died, show a flash when firing (so does your own weapon), and are not visible through containers or walls.
- Movement and looking respond at once, without a delay or steps; walking into a wall or another player should not make the view jump.
- Triangle twice returns to the first weapon; the ammo counter changes with each press.
- Map change: start the server with a rotation, for example
  `+set scr_war_timelimit 0.5 +set sv_maprotation "map mp_killhouse map mp_shipment"`.

`mp_carentan` only fits if its render pack was converted with the environment variable `COD4PS2_MIN_TRI_AREA=30`.

## When it fails

| Symptom | Cause |
|---|---|
| Server log: "Unpure client detected" | add `+set sv_pure 0` |
| No connect line in the server log | wrong address in `server.txt`, Ethernet not set to Sockets, or the firewall |
| `MAP ... HAS NO PS2 DATA` on screen | that map was not converted and staged |
| Spawned but cannot fire | `bot_count` is 0 |

The client's own log is `logs\emulog.txt` in the PCSX2 folder.

## A second player without a screen

With the server running, this joins a test player that walks, turns and fires, and prints what it sees:

```powershell
powershell -NoProfile -File scripts\headless_client.ps1 -Seconds 120
```

Options: `-Hunt` aims at enemies and fires (it prints shots, hitmarks and its own kills), `-Ahead` stamps commands the old way, and `-Lag 100` delays its commands by 100 ms.

## Props

Maps need converting again after the props change: run `render` for each map, then `collision` (smaller files, needed to fit the larger maps), then `scripts\stage_data.ps1`. `render --no-props` leaves props out; `COD4PS2_PROP_TRIS` changes the triangle budget shared by a map's prop models (default 22000; 11000 for `mp_convoy`).

## Frame captures

In a development build (`-DCOD4PS2_DEV`, see HARDWARE_TESTING.md) with `build/bin/cod4ps2/view.txt` present (one line: `x y z yaw pitch`, map units and degrees), the client holds the camera there, writes `cod4ps2/shot00.tga` from its own framebuffer and hides the debug overlay. Use one boot per pose: the frame loop does not survive the readback. Delete `view.txt` afterwards. Captures belong in `build/shots`.

## Combat load in the bench (`stress.txt`)

The fixed-pose bench draws no players, weapon, effects or HUD. In a `-DCOD4PS2_DEV` build, `cod4ps2/stress.txt` next to `view.txt` and `bench.txt` adds them (offline, no server; not in a release build). One line:

```
players firing smokes blasts weapon      e.g.  17 6 3 4 4
```

- `players` (0-64) stand 180-1540 units ahead of the first camera pose, on the floor there, two teams, mixed stances, two thirds of them walking to and fro. The first `firing` of them flash and are heard.
- `smokes` and `blasts` (0-8 each) are effects ahead of the camera.
- `weapon` is a weapon number (4 is the AK-47; 0 none): held, firing every third frame. The HUD and a full kill feed are drawn whenever the file is there.
- Positions follow the frame number, so two runs give the same counts, and two runs of one ELF the same screenshot. Other players' muzzle flashes are seeded from the cycle counter, so screenshots of two builds can differ in them. Modes `fixed`, `adaptive` and `turn`; `replay` ignores the file.

The timers are in `bench.out`: `trace` (hidden-player lines; `in_wait` is the part run while waiting for VU1), `players` (body drawing, of which `body_xform`), `fx`, `gun`, `hud`, plus a `stress=` line with `lines` (lines traced a frame), `checked` (players answered a frame) and `player_tris` (body triangles tested). `scripts/bench_maps.ps1` leaves `stress.txt` where it is: delete it to go back to the plain bench. It is not a match: nothing is received or predicted, some players stand in places no player would, and GS fill is not modelled by PCSX2.
