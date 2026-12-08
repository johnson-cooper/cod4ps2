# Hardware testing

Only what is recorded below has been seen on a console. Nothing else in this repo may be described as hardware-validated.

| Date | Console model | Storage | Build | Launch | Result |
|---|---|---|---|---|---|
| 2026-12-07 | PS2 Slim (SCPH number not recorded) | removable storage (device not recorded) | v0.0.1 | not recorded | boots, joins a CoD4x server over Ethernet, world draws correctly (maintainer's report: "everything works") |
| 2026-12-08 | PS2 Slim (SCPH number not recorded) | not recorded | v0.0.2 changes (before the version number was bumped) | not recorded | on a CoD4x server: grenade, launcher and knife changes, end-of-match scoreboard and weapon switching without the freeze (maintainer's report: "everything works") |
| 2026-12-08 | PS2 Slim (SCPH number not recorded) | not recorded | v0.0.3 changes (before the version number was bumped) | not recorded | control settings (maintainer's report: "everything works"; which individual settings were tried is not recorded) |
| 2026-12-08 | PS2 Slim (SCPH number not recorded) | not recorded | v0.0.4 changes (before the version number was bumped) | not recorded | occlusion culling, smooth lighting and the corrected baked shading with re-converted maps (maintainer's report: "everything works"; maps tried and frame rates not recorded) |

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
