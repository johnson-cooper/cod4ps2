# Porting plan and milestone tracker

## 2026-12-13 merged optimisations (PCSX2 only)

A longer world chain (32,000 tags) sent in smaller pieces, a one-pass VU1 program (PIPE 3, the default), a development-only combat load for the bench, sight lines that stop at the first hit, and player bodies and the first-person weapon that write their own GS packets. The maintainer ran it on a console with re-converted maps and reported 30+ FPS on heavy maps (no figures). Next: measure there, then look at what a combat load still costs (PERFORMANCE.md).

## 2026-12-13 performance work

The default renderer reuses sort storage, stores only XYZ in clip scratch, and alternates two polygon buffers. Development captures now include repeatable turns. Compare A/B for sorting, Dbase/Dfinal for clipping and TurnBase/TurnD for motion. Compare TurnD/Epace for pacing at the one-field boundary. F16 moves world plane setup out of the batch loop and narrows EE work for prop meshes. Compare Fref/F16 on hardware with matched views and turns. Gtrace/Gfinal isolate hold entry on recorded flip intervals and repeatable turns. Matched scene playback now covers two eight-bot captures. Full network and input replay remains open. See [pacing tests](HARDWARE_BENCHMARKS.md#recovered-bursts-and-renderer-replay). Keep the compact tag trial B/C separate. See [plan](NEXT_GEN_OPTIMIZATION_PLAN.md), [benchmark record](HARDWARE_BENCHMARKS.md), [VU1](VU1_OPTIMIZATION.md) and [visual protocol](PC_VISUAL_PARITY.md). Lighting and residency remain research items.

Last updated 2026-12-07. "Done" below means seen working in PCSX2 unless hardware is named.

| # | Milestone | Status |
|---|---|---|
| 0 | Technical investigation | mostly done; install version not matched to a known 1.7 table |
| 1 | Native PS2 foundation | done in PCSX2 |
| 2 | Original asset converter | collision, render mesh, textures, first-person weapons (poses and reload frames), their fire/reload sounds and one player body per team done; no other animation clips or audio |
| 3 | Shipment renderer | done in PCSX2; other maps also load, several well below 30 FPS |
| 4 | Movement | standing, jump, sprint, crouch and prone through the server |
| 5 | First-person weapons | partial: fire, reload, ADS, switch, melee, ammo HUD, weapon and hands model, original reload animation, fire and reload sounds, simple muzzle flash; no other animations or effects |
| 6 | Connection | join, snapshots, usercmds, own-movement prediction with smoothed correction; no mantle or ladder prediction |
| 7 | First match | partial: teams, bots, score, timer, scoreboard, kill feed, hit direction, map change, automatic rejoin; other players drawn as team bodies with a few poses, muzzle flash and a short death animation; no action or hit animations |
| 8 | Real hardware | started: boots, networks and plays on one PS2 Slim (HARDWARE_TESTING.md); no measurements yet |
| 9-10 | Expansion, advanced | extra maps partly covered |

## Milestone 1 - verified (PCSX2 MCP build, 2026-12-06)

- Builds through PS2Build (`ps2.yaml`), 205 KB ELF at `build/bin/cod4ps2.elf`.
- Boots in PCSX2 (fast boot, host: file system); arenas created; GS 512x448 NTSC interlaced field mode, CT16 + Z16 (Z16S is requested; the installed gsKit replaces it).
- Textured, depth-tested 3D scene with near-plane and guard-band clipping; 1228 triangles/frame.
- 59.9 fps / 16.7 ms steady in PCSX2 (emulator figure, **not** hardware).
- DualShock 2 detected in analog mode (`PAD OK ANALOG` on the overlay). **Stick movement and button handling were not exercised** in this run (no input injection yet).
- Filesystem layer resolves `host:` root from argv[0] and reports a missing optional file gracefully.
- Memory: 26 304 KiB of arenas (map arena 21 MiB), 135 KiB peak use. See MEMORY_BUDGET.md.

Not done from M1: free-camera input test, long-run memory-growth test, any hardware test, game.ini parsing, USB/MMCE/HDD/disc device bring-up (only host: was exercised).

## Milestone 2 probe - real mp_shipment numbers (2026-12-06)

Source: cod4-decomp `assets` crate (pinned c468876) decoding `zone/english/mp_shipment.ff` from the local install; decode takes ~0.7 s, 47.5 MB inflated, 173.5 MB "external" (IWI images live outside the zone).

| Item | Count |
|---|---|
| Top-level assets | 540 (94 xmodels, 164 techsets, 147 sounds, 123 fx, 6 rawfiles, 1 each clipmap/commap/gamemap/gfxworld) |
| World surfaces / vertices / triangles | 2 541 / 78 580 (3.46 MB raw at the on-disk stride) / 54 185 |
| Distinct surface materials | 97 |
| Static model instances | 1 343 |
| Lightmaps / cells / portals / cull groups | 1 / 1 / 0 / 0 |
| World bounds (units) | x -8640..8448, y -5376..6912, z -64..2304 |
| Collision | 1 762 planes, 2 674 brushes, 2 689 brush sides, 123 nodes, 156 leafs, 32 cmodels, 1 611 collision tris, 607 aabb trees |
| Visibility data | 1 cluster (8 B) - **no usable PVS/portals in the map**, so PS2 visibility must be generated offline |

Implications: 54 k world triangles (plus 1.3 k static-model instances) is far beyond what a PS2 draws per frame at 30 fps, so converter-side
simplification, batching and an offline-generated visibility structure are mandatory, not optional. Collision data is small and can be kept exact.
Textures are not in the zone: they come from IWI files in the IWDs (`main/*.iwd`), via the same crate's `vfs` + `iwi` modules.

## Milestone 2 progress (2026-12-06)

Done: Cargo workspace with vendored `assets`/`logging` (unmodified, `third_party/cod4-decomp`); `tools/asset_converter` CLI
(`collision`, `validate`, `inspect`); install locator with required-file checks; C4PK container with checksums + corruption test; exact collision export of
mp_shipment (564 KB) validated structurally and compared field-by-field with the decoded clipmap (5 tests pass, one needs the install). Output is deterministic.
Gaps: static-model collision; iw3mp.exe version not matched to a known-1.7 table (crc32 recorded: befdb432).

### PS2-side pack + collision loader (2026-12-06)

Done: `src/core/crc32`, `src/filesystem/pak` (C4PK reader with full validation) and `src/collision/clp` (CLP loader, index/float validation,
`clp_point_leaf` / `clp_point_contents`, golden checker) in C. The converter's `golden` command writes `mp_shipment.points` (23,448 points: spawns at 6 heights,
brush centres, 20,000 seeded random points) with the answers of cod4-decomp's `sim::cm::CollisionWorld::point_contents`.

Verified:
- Desktop (MSVC `/fp:strict`, `scripts/test_native.ps1`): 22 entries load, 0 unresolved plane refs, **0 mismatches** over 23,448 points (7,173 non-empty), 9,826 single-byte corruptions rejected, 15 accepted (alignment padding only), truncation and non-pack input rejected.
- PCSX2 (emulator only, not hardware): the same pack and golden file loaded by the ELF through `host:`; `world: pack 564288 B read 8.1 ms, C4PK check 23.1 ms, CLP validate 2.3 ms`, `golden: 23448 points (7173 nonzero in oracle), 0 mismatches, 67.1 ms`. Frame rate stays 59.9 fps. So PCSX2's EE FPU emulation reproduces the oracle on this set. This says nothing about the real EE FPU; real-hardware rerun is pending (needs the user).

Not verified: on-screen overlay text was not inspected this cycle (log lines only); `iso`/USB/MMCE roots; only point contents are checked, not traces or movement.

Stage data for PCSX2 by copying `build/data/maps/mp_shipment.{pak,points}` into `build/bin/cod4ps2/maps/` (the fs root is the ELF directory).

Run: `cargo build --release -p cod4ps2-convert` then
`build\rust-target\release\cod4ps2-convert.exe collision --install "<CoD4 dir>" --map mp_shipment` (writes `build/data/maps/mp_shipment.pak`).

### Render-mesh export and viewer (2026-12-06)

Done: `cod4ps2-convert render` writes `mp_shipment.rnd` (800 KB, 674 batches, 53 956 triangles, 96 materials with real mean colours) - see ASSET_FORMAT. The ELF loads and validates it
(`src/renderer/rms.c`, same checks as the Rust validator) and draws it as a flat-coloured debug view with batch frustum culling, nearest-first ordering and a triangle budget.

Verified: Rust tests (8 pass, including an install-gated export-vs-decoded-world consistency + determinism test and corruption tests); native C test `test_rms` (0 coordinates outside bounds, no crash under 32 k structural flips, count-field changes always rejected);
PCSX2: pack loads, overlay and screenshot show recognisable mp_shipment container geometry, 59.9 fps at the 3 000-triangle budget (emulator only).

Not done: simplification, offline visibility, UVs/textures (the next export step), lightmaps, decals, alpha-tested materials, static models (1 343 placements are only in the collision pack), world collision in movement.

### Texture export and textured viewer (2026-12-06)

Done: RMS v2 (see ASSET_FORMAT): UVs, per-material PSMT8 textures (96 materials, median-cut palettes, CSM1 order), materials ordered by use. The ELF uploads them to GS VRAM (`GSTEXTURE` T8 + CT32 CLUT straight from the pack buffer) and draws the world with
perspective-correct ST/Q triangles (`gsKit_prim_list_triangle_goraud_texture_stq_3d`, one list per batch, REPEAT wrap), vertex tint x a camera-space headlight shade as modulation. Materials without a resident texture fall back to flat mean colour.

Verified (PCSX2 only): all 96 textures resident (1 376 KiB of VRAM, 2 768 of 4 096 KiB in use); screenshots show recognisable shipment containers with signage, grass, concrete walls and a fence, tiling correctly; 10 Rust tests (quantiser exactness/determinism, CSM1 swizzle involution, structure corruption, install-gated export-consistency + determinism);
native C test (96/96 textured, no flag/size mismatches, no crash under 38 k structural flips).

Bug found and fixed on the way: `GSTEXTURE.ClutStorageMode` is copied by gsKit into TEX0.CSM (bit 55). `GS_CLUT_STOREMODE_LOAD` (1) therefore selects CSM2 and every palette comes out scrambled; it must be 0. The CT32-expanded control texture drawn beside the T8 one proved the exported data was right.

### Viewer performance cycle (2026-12-06)

Done: RMS v3 (winding guaranteed, 320-unit cells); back-face culling in the viewer (front face = n . p0 < 0 in camera space, found by experiment: the first sign derived by hand showed only inner faces); EE COP0 cycle counters per phase on the overlay; cost-aware nearest-first batch order (squared distance over the root of the triangle count, so dense objects do not starve the ground); `rsqrt.s` and integer colour maths; `-fno-math-errno`; an adaptive triangle budget (scene phase target 20 ms, a 30 fps frame).
Measured (PCSX2, EE cycles as PCSX2 counts them, not hardware): the scalar C path costs about 1 200 EE cycles per submitted triangle (clip 137 + project 301 + packet fill 481 + setup/cull/backface); gsKit's list call is only about 1.3 ms of a 20 ms scene phase. The budget settles at roughly 2 000-2 500 triangles; the frame holds 30 fps (33.4 ms) in the tour views.
Also done: three-pass world drawing (opaque, alpha-tested, blended decals, with shares of the budget); decals are drawn with alpha blending (verified on screen in PCSX2). The alpha-test pass has no batches in mp_shipment and is untested.
Conclusion: the EE scalar ceiling is a few thousand triangles per frame. The next big step is a VU1 microprogram (transform, cull, clip-reject, project, STQ packet build, XGKICK); `dvp-as` is in the toolchain.

Superseded for the main path by the VU1 world renderer below; the EE scalar path remains as the fallback for batches that cross the near plane or the guard band.

### VU1 world renderer (2026-12-06)

Done: RMS v4 (sort key; decals/blends layered in the original order, which fixed the wrong-looking grass/gravel decals); VIF1/VU1 plumbing (`vu1.c`: direct DMA channel 1 with tag transfer, MPG upload, UNPACK, MSCAL, XGKICK onto GS path 1; libdma is not used because its fast-wait setup stalled gsKit's own DMA); a world microprogram (`vu1_world.vsm`, assembled by `scripts/build_vu1.py` with `dvp-as`) and its EE side (`vu1_world.c`).
Design: at map load the converter's indexed batches are unrolled into three streams (positions u16x4, UV s16x2, colour u8x4; 48 B per triangle, 2.6 MiB, padded to multiples of 4 triangles with zero-area triangles) with a static light (fixed sun + ambient, gain 1.45) folded into the colours. Per frame the EE culls batches by bounding sphere and frustum, sorts them (cost-aware nearest-first / layered by sort key), and for every batch wholly in front of the near plane and inside a 1400 px guard band builds a DMA chain: FLUSH, GS state (TEX0/TEX1/CLAMP/TEST/ALPHA via DIRECT), a 10-quadword constants block (matrix with the u16 dequantisation folded in, UV scale, GIF tag, offsets), then chunks of 24 triangles double-buffered (UNPACK x3, ITOP, MSCAL). The microprogram transforms, performs the near/guard clip test (CLIPw), projects (DIV), rejects back-facing and zero-area triangles (screen-space cross product, MAC flags), and kicks ST/RGBAQ/XYZ2 packets with XGKICK. Other batches use the EE scalar path.
Verified (PCSX2 only): the tour views show a continuous ground (the earlier budget-starved hole is gone), containers with signage, fences, concrete walls, gravel/grass decals and distant buildings; 16-34 k triangles per frame go through VU1 (250-620 batches, 0.9-1.8 k chunks) plus 0.3-0.7 k on the EE path; frames run 20-34 ms in PCSX2 (it is vsync-capped at 30 fps in the log's frame counter). Not verified: hardware timing, VU1 cycle counts (PCSX2 does not model them), the alpha-test pass (no such batches in this map), pad-driven camera.
Update (2026-12-06, later): RMS v5 and an offline playable-area cull. The cull halves the triangle count (54 185 -> 26 775) and in PCSX2 the tour holds 59.9 fps (vsync) in most views, scene 7-13 ms; the map arena is 4.5 MiB. Blend classes now come from the original state bits: container numbers (additive), stains (multiply, approximated), ground decals (alpha, vertex-alpha weighted) and the chain-link fence (alpha-tested) draw as intended in PCSX2 captures, replacing the black strips on the crates. Verified by screenshots in PCSX2 only.
Correction (2026-12-06): the ray/PVS visibility cull described above was replaced by a player-bounds cull (keep everything touching the box around the flood-filled playable area + 256 units, drop the rest) after the user reported a crate missing a face; A/B pixel diffs in PCSX2 showed the visibility cull dropped visible faces. mp_shipment is now 16 752 triangles / 320 batches / 62 materials; the crate view is pixel-identical to the uncut pack except for the removed outside scenery. Per-vertex baked sun shadow + sky occlusion (collision rays) was added to the vertex tints. PCSX2 only.
Look pass (PCSX2 captures only): background changed from a dark navy placeholder to the sky cube map's average colour, static light gain 1.45 -> 1.8; the tour now reads as overcast daylight. Lightmaps: decoded far enough to try (primary L8 = sun mask, secondary upper half = lit colour, `lm_uv` = atlas coordinates); a per-vertex bake (`render --lightmap`) was built and compared in PCSX2 captures against the occlusion bake: no clear gain and shadow smears from sparse vertices, so it stays an experimental flag and the occlusion bake remains the default. Revisit only with triangle subdivision or per-pixel lighting.
Still open: microcode is straightforward, not software-pipelined; no per-triangle near-plane clipping on VU1 (such batches fall back to the EE); no lightmaps; the chain is built and sent per pass with a wait, not overlapped with EE work; no offline visibility cull yet.

Not done: lightmaps / baked lighting, normals (static light in the VU1 path derives from geometric face normals; the EE path still has the headlight placeholder), decals, cut-outs (fences are skipped), blend, detail maps, mip-mapping, offline visibility, simplification, texture streaming (everything is resident), static models.

## Next engineering priorities

1. (done, see above) PS2-side C4PK loader + CLP validator.
2. (mesh + textures done, see above) Remaining render data: offline visibility, simplification to a per-frame budget, lightmap/baked lighting (needs the lightmap semantics verified), cut-out/decal/blend rendering.
3. Static-model collision export (XModel collision geometry) so prop collision matches.
3. (done, see above) VU1 world path; next: optimise the microcode (software pipelining, fewer stalls), overlap chain building with DMA, offline playable-area / visibility culling, lightmaps.
4. (`sim::cm` world trace done, 2026-12-06: `src/collision/clp_trace.c`, bit-exact on 9 870 golden traces incl. terrain triangles and borders, desktop test `scripts/test_native.ps1`; a placeholder walk mode uses it) Still to do: remaining `sim::pm` (stand/crouch/jump/sprint/prone-basics are ported in `src/sim/pm_stand.c`; prone turning/verify, ladders, mantle, hard landing, ADS scales are not), brush submodels, entity/capsule traces, brush submodels; static-model collision is needed only for bullets/sight (hulls ignore props in the original).
5. Network bring-up: NETMAN/smap, UDP connect to a pinned `cod4e-server`. **Status (2026-12-06, PCSX2 Sockets mode only):** the ELF connects to a PC `cod4e-server` (sv_pure 0), joins a team and class, spawns, decodes the full snapshot (playerstate, inventory, entities, HUD, objectives), and plays: stick move/turn, jump, fire, reload, crouch, ADS (FOV zoom), sprint and melee were exercised with keyboard keys bound to the pad; other players draw as markers; HUD shows health, clock, scores, ammo, compass and waypoint arrows; level changes rejoin, and a level without PS2 data shows a message. Later the same day (PCSX2): the ammo counter reads a converter-made weapon table (`cod4ps2-convert weapons`), and the client loads the level the server is on at runtime (mp_shipment, mp_crash and mp_killhouse were converted; Shipment <-> Killhouse rotation verified; Crash is slow in busy views). Weapon switching works on triangle (melee on R3) in PCSX2. Not done: a real controller, hardware (no hardware result of any kind), character models and animation, sound, voice, prediction and lag compensation, maps beyond those listed (Vacant, Bog and Cargoship also join and render in PCSX2 after the connection buffers and 20 MiB map arena changes; Strike, Convoy, Citystreets, Bloc, Crossfire, Overgrown, Countdown and Creek also run with VU1 after the texture-release change; Carentan needs the reduced-triangle conversion (COD4PS2_MIN_TRI_AREA=30)). Details and caveats in KNOWN_ISSUES.md and NETWORK_PROTOCOL.md.
6. Props (2026-12-07, PCSX2 only): static and destructible/animated script models that have collision are exported as instanced, simplified meshes and drawn with distance and triangle limits. Not done: collision against prop meshes for bullets and sight, destruction states, animation. Hitmarker and team mate names were added the same day.

7. Graphics and frame rate pass (2026-12-07, PCSX2 only): see KNOWN_ISSUES.md and PERFORMANCE.md. Next: a check on real hardware, lighting that does not shade per large triangle.

8. Menu, classes, grenades, perks and server browser (2026-12-07, PCSX2 only): done as described in KNOWN_ISSUES.md.

9. Server browser split by `noauth.txt` and a CoD4x 21.3 `sv_noauth 1` check with the desktop probe (2026-12-07; see KNOWN_ISSUES.md).

10. CoD4x stage 1 (2026-12-07, desktop and PCSX2): the PS2 client connects to a private 21.3 `sv_noauth 1` server and reads the game state; CONNECT TO IP menu entry.

11. CoD4x stage 2 (2026-12-07, desktop and PCSX2): message compression (table from the user's install), server messages and commands, proper disconnect, map change.

12. CoD4x stage 3 (2026-12-07, desktop and PCSX2): user commands, entity baselines and snapshots, the match drawn on the PS2; Choose Class before spawning on both protocols.
13. CoD4x over the internet (2026-12-07, PCSX2): delta snapshots, a command every frame, hit marker.
14. CoD4x movement, kill feed and scoreboard (2026-12-07, PCSX2): eight-way movement as the protocol carries it, an even view clock, obituary events, the `b` score command.
15. HUD, class screens and progression (2026-12-07, PCSX2): `ui.hud` from the install, mode-aware score line, weapon pictures and perk icons, ranks, XP and unlocks.
16. Camouflages and other players' gunfire (2026-12-07, PCSX2): six finishes on the first-person weapon, chosen in Create a Class; other players' shots heard with distance and direction.
17. Occlusion culling (2026-12-08, desktop and PCSX2): the converter works out per 256-unit cell what is behind walls (`rms/vis`), and the PS2 skips those world surfaces and props. Next: distance levels of detail for characters (more than the present two) and props.

## Not done (2026-12-07)

- CoD4x match, what is left: team modes checked (team scores on the scoreboard), grenade-throw and knife animations, translated HUD text, loading mods or servers with `sv_pure 1`, testing with more players and other modes.
- Any real-hardware run (milestone 8; needs the user).
- Original art on the remaining menu screens, challenges other than the camouflage ones, prestige, memory card saves, widescreen and quality options.
- Audio: footsteps, ambience, menu sounds, the original's distant gunfire sounds and occlusion.
- Animations and particle effects beyond the ones listed; mantle and ladder prediction.
- HDD and disc storage, a hardware check of USB and MMCE; offline play and bots on the PS2.

## Distance fading (2026-12-07)

Done: VU1 microprogram scales vertex alpha by distance; ground layers, cut-outs, props and solid batches at the limit fade instead of popping (see KNOWN_ISSUES.md). mp_crossfire camera tour in PCSX2: 30.0 FPS before and after; world time 18-22 ms before, 22-26 ms after; 870-990 batches before, 1,550-2,190 after.

## Sprint animation and weapon hand-over (2026-12-07)

Done: original sprint animation on the view model; server weapon selection is followed (see KNOWN_ISSUES.md).

## Saved server list, USB and MMCE (2026-12-07)

Done: the browser lists servers joined before instead of the CoD4x master list (checked in PCSX2). USB and MMCE driver loading and on-screen boot errors are written and built, **not tested on any device**.

## End-of-match scoreboard and background weapon loading (2026-12-08)

Done: the scoreboard shows during the intermission; weapon meshes and sounds load on their own thread. Checked in PCSX2, then confirmed on hardware by the maintainer (see KNOWN_ISSUES.md).

## Control settings (2026-12-08)

Done: dead zones, sensitivities, look response, stick and button layouts, aim and sprint toggles, vibration. Desktop tests and PCSX2, then reported working on hardware by the maintainer.

## Frame rate, first fixes (2026-12-08)

Five switchable speed fixes are in (see PERFORMANCE.md). Next: a console reading with them on and off, and a `NO PIXELS` reading to split VU1 from GS time. That split decides whether triangle strips (VU1) or texture and fill work (GS) comes next.
