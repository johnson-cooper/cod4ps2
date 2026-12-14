# Hardware testing

## 2026-12-13 controlled capture

Follow [Hardware benchmarks](HARDWARE_BENCHMARKS.md) for the prepared ELFs, bench.txt controls and exact poses. Use a separate writable test folder and archive previous bench.out and shot00.tga before each boot. Keep TIMING and NO PIXELS for separate diagnostic runs.

Only what is recorded below has been seen on a console. Nothing else in this repo may be described as hardware-validated.

| Date | Console model | Storage | Build | Launch | Result |
|---|---|---|---|---|---|
| 2026-12-07 | PS2 Slim (SCPH number not recorded) | removable storage (device not recorded) | v0.0.1 | not recorded | boots, joins a CoD4x server over Ethernet, world draws correctly (maintainer's report: "everything works") |
| 2026-12-08 | PS2 Slim (SCPH number not recorded) | not recorded | v0.0.2 changes (before the version number was bumped) | not recorded | on a CoD4x server: grenade, launcher and knife changes, end-of-match scoreboard and weapon switching without the freeze (maintainer's report: "everything works") |
| 2026-12-08 | PS2 Slim (SCPH number not recorded) | not recorded | v0.0.3 changes (before the version number was bumped) | not recorded | control settings (maintainer's report: "everything works"; which individual settings were tried is not recorded) |
| 2026-12-08 | PS2 Slim (SCPH number not recorded) | not recorded | v0.0.4 changes (before the version number was bumped) | not recorded | occlusion culling, smooth lighting and the corrected baked shading with re-converted maps (maintainer's report: "everything works"; maps tried and frame rates not recorded) |
| 2026-12-13 | PS2 (model not recorded) | not recorded | 0.0.14 development build with PIPE 3 (before the version number was bumped), maps re-converted with 384-unit batches | not recorded | maintainer's report: "works amazing", 30+ FPS even on heavy maps (no capture or per-map figures recorded) |

## How to test the current build

1. Build: `ps2build build` in the repo root (or the PS2Build MCP). Output: `build/bin/cod4ps2.elf`.
2. Copy `cod4ps2.elf` and the folder `build/bin/cod4ps2` side by side into one folder on a USB stick (FAT32 or exFAT) or an MMCE device, about 270 MB. The data comes from your own game files: do not share it. Start the ELF from that device with a file browser such as wLaunchELF.
3. Expect: a text screen listing the modules, then the main menu. `cod4ps2/server.txt` holds your server's address (line 2, optional: "ip mask gateway" instead of DHCP); CONNECT TO IP works without it. Multiplayer needs the network adapter.
4. Report: console model (SCPH-xxxxx), launcher, storage, the last text on screen if it stops, and with OPTIONS > DEBUG OVERLAY on, the FPS and frame-ms lines in a match, and any glitches.

Note: started from `mass:` or `mmce` the program loads its own pad and storage modules. Which of the two has run on a console is not recorded; MMCE in particular is unconfirmed.

## Results

- 2026-12-07 (user, component cables; console model, storage and launcher not recorded): boots, no crash, about 1 frame per 20 s in the main menu, menu text barely legible. Fix built, waiting for a rerun.

- 2026-12-07, second run (PS2 slim, ethernet to a wireless bridge): frame rate drastically improved; join stayed at "waiting for the network".

- 2026-12-07, third and fourth runs: with a fixed address nothing was received; the console turned out not to be connected to the network (not a software fault). Once connected it joined.
- 2026-12-07, fifth run: world geometry invisible until close; photos showed `VU1 STOP` (VIF1 DMAtag mismatch). Fixed by masking that error.
- 2026-12-07, sixth run: walls and buildings draw; maintainer reports everything working. No frame-rate figures or map list recorded.

## Benchmark procedure for optimization builds (written 2026-12-09, nothing here has been run on a console yet)

Purpose: tell apart "the EE is the limit" from "VU1 / the GS is the limit", and compare an optimized build against the one before it on the same spot.

1. Keep the previous ELF (for example `cod4ps2_0.0.7.elf`) next to the new one, each with the same `cod4ps2` data folder. Re-conversion is not needed for the changes listed in `OPTIMIZATION_REPORT.md` unless it says so.
2. Pick one map and one fixed spot: join the same server, stand still at a spawn, face the same way (the spawns are the same each time the map loads), and let 30 seconds pass.
3. OPTIONS > DEBUG OVERLAY: choose TIMING, photograph the panel. Then choose NO PIXELS (scene scissored to 2 x 2 pixels), wait 10 seconds, photograph again. A big drop in WAIT VU between the two means filling pixels is the limit; little change means the EE, VU1 or geometry transfer is.
4. Repeat with the other ELF. Write down: console model (SCPH-xxxxx), video mode (NTSC or PAL), map, build, FPS, ms per frame, the three numbers on the CHAIN, CLIP and WAIT VU lines, vertical sync wait, batches.
5. Use the development bench.out wait_dma, wait_vif_vu and wait_gif fields for sequential poll stages. The earlier periodic stage log is absent in 0.0.13. These stages exclude useful callbacks and do not isolate hardware utilization.
6. Report photos, not impressions. A change counts as helping only if the frame-ms or the stage line moves by more than the variation between two photos of the same build.

### Frame rate settings (0.0.8)
OPTIONS has three switches, saved in `profile.txt`:
- PLAYER MODELS: BALANCED (default) draws a 900-triangle body for players 3 to 7 m away and the full body (about 1,700 triangles) only closer; DETAILED draws the full body out to 7 m. The middle body is in the player files from the 0.0.8 converter; files from an older converter still load and have no middle body, so the two settings look the same until you convert again. Flag `M1`/`M0` on the first timing line.
- DISTANT DETAIL: AUTO (default) lets props and decals give up detail while a frame is slow (props 6,000 to 3,000 triangles, decals and terrain blends about 8,000 to 3,500 triangles and 80 m to 35 m); it tightens only once the solid surfaces are down towards their floor and the frame is still above 31 ms, and relaxes below 27 ms. FULL never does. Flag `D1` when it is tightened.
- VU1 PROGRAM: how the world's triangle strips are drawn. PIPE 3 (default since 0.0.14) is the one-pass program (`vu1_world_pipe3.vsm`, see `VU1_OPTIMIZATION.md`; run on a console by the maintainer: if the world breaks or `VU1 STOP` shows, go back to PIPE 2 and report it), PIPE 2 the throughput-scheduled program (`vu1_world_pipe2.vsm`), PIPE 1 the earlier revision (`vu1_world_pipe.vsm`), ORIGINAL the unscheduled strip program of 0.0.8 to 0.0.10 (`vu1_world_strip.vsm`). All four draw the same pixels in PCSX2; Profiles saved by 0.0.13 or older keep their own choice. Saved in `profile.txt` as `vu1_program`. Useful for comparing timings on one map without rebuilding.
- PERFORMANCE (0.0.12, OPTIONS > PERFORMANCE, saved in `profile.txt`): the world's far detail follows the frame time. When the CPU work of a frame passes a limit, the number of solid world triangles queued is set from what the last frame queued, nearest first, so the farthest surfaces fade out; it climbs back slowly when frames are short. Sliders: FRAME RATE PRIORITY (`perf_react` 0 to 10, default 5: it acts at 33 minus 0.8 times the value in ms of work, so 29 ms at 5, aims 2 ms lower and climbs back 4 ms lower), HOW HARD IT CUTS (`perf_cut` 1 to 10, default 5: the largest cut of one update, in tenths), LEAST WORLD DETAIL (`perf_floor` 0 to 9, default 3: the fewest triangles, 4k to 60k, 10k at 3) and BODIES WITHOUT A GUN (`perf_bodies` 0 to 3, default 0: a corpse with no dropped weapon within 150 units is not drawn after 1.5 s, 3 s, 6 s, or never). The TIMING and NO PIXELS overlays hold the amount drawn still, so judge the effect with the overlay off or on FULL. The TIMING overlay shows the two limits as `LIM batches/triangles K`. The TRIANGLE CAP row at the top switches the cap off completely (the three sliders are then hidden); on is the default. Tested on a console by the maintainer.
- RECOIL VIEW KICK: ORIGINAL (default) kicks the view with each shot by the weapon's own numbers (`wkick.tbl`); OFF keeps it still. The scope's idle sway and holding the breath (L3) are always on and need `wfeel.tbl` and a `netfields.tbl` from this version.
- HIDDEN CHECKS: FULL (default) looks for players behind walls every frame; HALF every other frame, so a player who steps out from behind a wall can show up 33 ms late. Flag `S1` for HALF.
On from boot with no setting: the VU0 player body transform (B1), cluster culling in the VU1 world path (K1) and the per-cluster EE clip path. The VU0 clip transform stays off (C0): it is not bit for bit the FPU's and was never timed on a console. With a timing overlay up, SELECT+LEFT flips B, SELECT+RIGHT flips C and SELECT+UP flips K, for one-off comparisons (same spot, same players in view; WORLD, WAIT VU, PLYR and the `T` count are the numbers to read). The timing overlay holds the amount drawn still, so DISTANT DETAIL does nothing visible while it is up: photograph with the overlay off or compare on a heavy view. Cluster culling is lossless by design (only clusters facing away or wholly off screen are left out); PCSX2 showed one pose with 1% of pixels one colour step different (KNOWN_ISSUES).

### Development build
The text files that steered a test build (`map.txt` to pick the level, `view.txt` for fixed camera captures, `autojoin.txt`, `selftest.txt`) are only read when the program is compiled with `-DCOD4PS2_DEV`. A release build ignores them. The strip-program switch `pipe.txt` and the `body.txt`, `clip.txt`, `trace.txt` and `cluster.txt` options of the 0.0.7 development builds are gone (their defaults are above).
