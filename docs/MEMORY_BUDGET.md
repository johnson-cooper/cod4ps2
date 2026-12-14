# Memory budget

## World chain buffer, 2026-12-13

`TAG_CAP` went from 16,000 to 32,000 DMA tags (16 bytes each): 500 KiB in the map arena, 250 KiB more than before. A heavy view writes about 20,000 tags a frame (peak 22,074 on a Countdown turn), so the old buffer made the EE wait for VU1 in the middle of the frame. Map arena used after the world on all 20 maps before the change, of 20,864 KiB (PCSX2): Convoy 18,462, Carentan 18,413, Strike 18,327, Overgrown 17,474, Countdown 17,342, Citystreets 17,238; the rest 16,240 or less. The tightest map keeps about 2,150 KiB free after the increase, so the size is fixed rather than taken from the free space. Development captures allocate from the same remainder.

Rechecked on the merged build (PCSX2, developer ELF, all 20 maps): no failed map or permanent allocations. Map arena after the world: Convoy 18,712, Carentan 18,663, Strike 18,577, Overgrown 17,724, Countdown 17,592 of 20,864 KiB, so 2,152 KiB free on the tightest. Permanent arena: Carentan 3,331 of 3,584 KiB is the highest (253 KiB free). The release ELFs booted with 4,256 KiB of heap headroom left above the arenas (3,584 required).

## Capture storage and pacing, 2026-12-13

The release adds one unsigned pending counter to FramePace (24 to 28 bytes on EE, before compiler optimization). Its calm counter measures consecutive on-time flips while unheld and unpadded recovery work while held. No new release allocation, DMA buffer or VRAM reservation.

Development only, in addition to FrameStats, bench_init reserves 60 bytes per measured frame from ARENA_MAP for bench.trace. Record and replay also allocate 700 bytes per warm-up and measured frame. With 120 + 1,200 frames this adds 72,000 + 924,000 = 996,000 bytes before alignment. The 64-byte file header lives outside the arena. A fixed 16 + 60 capture needs only 3,600 bytes before alignment. The code checks available space including two alignment allowances before allocating. Use shorter windows on full maps. Storage persists until map reset. The recording uses up to 16 player poses per frame and is cancelled on overflow. This limit never filters players in gameplay.

Gpace and Gfinal Shipment replays each used 4,336,544 map bytes, 3,327,058 permanent bytes and 3,434,496 VRAM bytes. VRAM during the Gpace and Gfinal live records measured 3,622,912 bytes. Compare like modes with identical settings. See [capture protocol](HARDWARE_BENCHMARKS.md#recovered-bursts-and-renderer-replay).

## Prop clip groups, 2026-12-13

One ClipGroup holds six unsigned 16-bit bounds, 12 bytes for up to 16 prop triangles. Mesh instances share the same groups. The map allocation occurs after the temporary strip data is consumed. A prop has no cluster list, so its existing g_cbase slot indexes groups. The current batch may borrow the existing 3,072-index EE array. The four world plane floats add 16 bytes to Vu1View. The allocator declines the optional table if its cost plus alignment exceeds the remaining space. vu1w_init clears the pointer on a map change.

Across 20 fixed PCSX2 views the final map usage increase ranged from 8,448 to 21,478 bytes including alignment, averaging 17,456. Maximum map arena peak rose from 18,704,084 to 18,712,532 of 21,364,736 bytes. Permanent arena use and GS allocation matched per map. Arena capacities and asset formats are unchanged.

## 0.0.13 clip scratch, 2026-12-13

scene_set_world sizes camera scratch to the largest batch. The old 20 bytes per vertex held XYZ and UV. The new 12 bytes hold XYZ, plus the same separate flag byte as before. Quantized UVs remain in the source mesh. B to Dfinal or Epace saved 6,608 to 78,160 bytes of aligned permanent arena use across 20 PCSX2 boots, averaging 19,411 bytes. The maximum permanent high water fell from 3,557,787 to 3,523,290 bytes. The map peak remained 18,704,084 bytes. GS allocation was unchanged per pose. Arena capacities are unchanged. Two 12-vertex polygon arrays remain on the stack. The extra three-vertex copy is gone.

## 0.0.13 sort scratch, 2026-12-13

Two 8,192 × 8-byte arrays serve the world. Distance sorting returns the result to the source after two stable passes. Prop sorting borrows the idle scratch for at most 1,024 records. Class selection takes it next. Only the final class may overwrite the world list, once selection is complete. The three layer passes leave output there. These are EE-only lists and no DMA tag points into them.

The instrumented ELF BSS fell from 1,054,276 to 988,740 bytes. Removing prop sort scratch from props_init saved 8,192 permanent bytes on each of 20 PCSX2 boots. The arrays in the map arena, frame scratch sizes and GS allocations are unchanged. The largest observed B permanent peak was 3,557,787 bytes of 3,670,016, map peak 18,704,084 of 21,364,736. Development capture reserves 4,800 bytes of interval samples plus counters. Release omits them. See [per-map results](HARDWARE_BENCHMARKS.md).

Status: **Milestone 1 measurements, PCSX2 only.** Nothing here is hardware-validated.

## EE RAM (32 MiB)

`mem_boot()` carves five arenas out of one `memalign` block at boot; there is no malloc/free in the frame loop.

| Arena | Size | M1 peak use | Purpose |
|---|---:|---:|---|
| perm | 3584 KiB | 0 | boot-to-power-off data |
| map | 20864 KiB | 87 KiB | per-map geometry (reset on map change) |
| tex | 256 KiB | 48 KiB | EE-side texture staging |
| frame0/frame1 | 512 KiB each | 0 | per-frame scratch, double-buffered |
| **total** | **26368 KiB** | **135 KiB** | |

With the collision pack, the golden file and the textured render pack loaded (PCSX2, 2026-12-06): arena peak total 3 705 KiB of 13 312 KiB; map arena 3 479 KiB
(564 KB collision pack + 375 KB golden file + 2 475 KB render pack incl. 1 057 KiB of texture data, all used in place, no copies); perm arena 178 KiB (batch transform scratch 31 KiB, ST/Q vertex list 90 KiB, GSTEXTURE table).

With the VU1 world path (PCSX2, 2026-12-06): arena total 6 921 of 13 312 KiB; map arena 6 695 of 8 192 KiB, of which the unrolled VU1 streams take 2 599 KiB (55 460 padded triangles x 48 B), the DMA tag array 219 KiB and the per-batch constant blocks 350 KiB; perm arena 178 KiB. The streams were first allocated in the 2 MiB perm arena and did not fit; they live in the map arena.

GS VRAM (PCSX2 log): 2 768 of 4 096 KiB in use with all 96 world textures resident (1 376 KiB for textures + CLUTs, 1 057 KiB of data plus allocation granularity). Textures are uploaded most-used first and stop at a 256 KiB free-VRAM floor.

Earlier, with only the collision pack and the golden file loaded (PCSX2, 2026-12-06) (PCSX2 log, 2026-12-06): arena peak total 1053 KiB of 13312 KiB. The map arena holds the 564 KB pack
(CLP structures point into it; no copy) plus the 375 KB golden test file (dev-only).

Measured in PCSX2 (build 2026-12-06): RAM above the image end = 31 510 KiB (`GetMemorySize() - _end`; the ELF file is ~205 KiB).
`HEAP_HEADROOM` of 4 MiB is held back for the SDK, stacks and IOP RPC buffers. The arenas are the illustrative plan from the
brief (map 8, tex+staging 2, ...), not yet evidence-based; they will be resized once real map data exists.

Note: a "probe the largest malloc" approach was tried and rejected - newlib's `sbrk` happily "succeeds" past real RAM in PCSX2
(reported 32 752 KiB), so the figure above is a static estimate from the linker's `_end`.

## GS VRAM (4096 KiB)

| Item | KiB |
|---|---:|
| 2 x 512x448 CT16 draw buffers + 512x448 Z16 (Z16S is requested; gsKit replaces it) | 1344 |
| M1 test textures (3 x 64x64 CT32) | 48 |
| Used total (overlay) | 1392 |
| Free for textures | ~2700 |

Polaris' budget table (`ps2/proto/src/gs_budget.h`) is the model for the per-owner VRAM budget we will add (frame / world /
viewmodel / players / fx / ui).

## IOP / SPU2

Not used yet.

With the culled render pack (RMS v5, 26 775 triangles; PCSX2, 2026-12-06): arena total 4 760 of 13 312 KiB; map arena 4 534 of 8 192 KiB (the VU1 streams shrink with the triangle count); perm arena 177 KiB; GS VRAM 2 539 of 4 096 KiB (79 textures, 1 195 KiB).

With the player-bounds-culled pack (16 752 triangles; PCSX2, 2026-12-06): arena total 3 772 of 13 312 KiB; map arena 3 547 of 8 192 KiB; GS VRAM 2 302 of 4 096 KiB (62 textures, 958 KiB).

Restored to the pre-2026-12-06-flicker-report state (RMS v6 mips, 128-unit cells, 16-bit depth, flat 1.2x tint; PCSX2 only): arena 4 002 of 13 312 KiB; GS VRAM 2 750 of 4 096 KiB (textures 1 374 KiB). The 24-bit depth experiment cost +450 KiB VRAM and was reverted.

## Network session (2026-12-06, estimate only)
The `Session` struct is static and holds, among other things, the localized-string table (512 x 40 B = 20 KiB), two entity lists (96 entries each), 24 HUD elements and the weapon inventory words (2 x 128 x 4 B = 1 KiB). Its total size was not measured; the arena figures in the PCSX2 overlay (4 002 KiB used, 13 312 KiB arenas) were unchanged by it. Nothing here is hardware data.

Larger level (PCSX2, 2026-12-06, mp_crash chosen through cod4ps2/map.txt): the 8 MiB map arena overflowed (4 failed allocations, VU1 path off), so it is now 14 MiB (arenas total 19 456 KiB of the 30 916 KiB above the image). With Crash the map arena peaks at 13 118 KiB of 14 336 KiB: 2.5 MB collision pack, 0.5 MB golden, 4.7 MB render pack plus the VU1 streams; no failures, VU1 active (1018 batches). Little headroom is left for anything bigger than Crash.

Runtime map change (PCSX2, 2026-12-06): Shipment -> Killhouse -> Shipment through a rotation server. Map arena peak 7 997 KiB with Killhouse loaded (3 704 KiB with Shipment), arenas total 19 456 KiB; after each change the perm arena and GS VRAM pointer are rewound to their pre-load values, so use does not accumulate (perm 177 / 170 KiB after two changes).

mp_cargoship (PCSX2, 2026-12-07): with the 14 MiB map arena it used 14 156 KiB and had 1 failed allocation (VU1 path off, 26k triangles dropped), so the map arena is now 20 MiB (arenas total 25 600 KiB of the 30 837 KiB above the image). Cargoship then peaks at 14 528 KiB with 0 failures and VU1 active (687 batches). The arena use is not a fixed multiple of the file sizes (about 1.5x for Bog, 1.9x for Cargoship), so fit must be tested per map. mp_strike (PCSX2, 2026-12-07; 12.5 MiB of files) joins and swaps but overflows the 20 MiB arena (20 282 KiB used, 2 failed allocations, VU1 off, 20 FPS on the CPU path); it is not supported. Any map with above about 10 MiB of converted files (carentan, convoy, citystreets, countdown, overgrown, strike, creek, bloc, crossfire, backlot, pipeline) is expected to overflow; farm (9.3 MiB) and broadcast (8.7 MiB) are untested.

mp_farm (9.3 MiB of files) peaks at 17 603 KiB of the map arena and mp_broadcast (8.7 MiB) at 14 575 KiB, both with 0 failures (PCSX2, 2026-12-07): about 1.7-1.9x the file size for the larger maps, so about 10.5 MiB of files is the limit of the 20 MiB arena.

mp_pipeline (10.5 MiB of files) peaks at 20 382 of 20 480 KiB and mp_backlot (10.8 MiB) at 19 832 KiB, with 0 failures (PCSX2, 2026-12-07): the 20 MiB map arena is effectively at its limit. The arenas cannot grow much more (25 600 of 30 837 KiB above the image is already used), so bigger maps need a smaller render pack or streaming.

Update (PCSX2, 2026-12-07): the golden points are now released after the collision check, and the map arena is 21 MiB (arenas total 26 624 KiB; the boot check needs arenas + 4 096 KiB headroom <= the 30 837 KiB above the image, so 21 MiB is the ceiling: 22 MiB fails at boot with "mem: RAM above image ... < arenas"). mp_strike still has 1 failed allocation at 19 988 / 21 504 KiB used: the failed block is larger than the 1.5 MiB left, so Strike needs the render/VU1 data to shrink, not a bigger arena.

Texture release (PCSX2, 2026-12-07): `rms/texdata` is now the last section of the render pack (converter change; re-convert the maps). Once the textures are in VRAM, `scene_set_world` hands that memory (about 2.1-2.5 MiB) back to the map arena before the VU1 streams are built; an older pack with the sections in the old order is left alone (the check needs texdata to be the buffer tail). This made `mp_strike` fit: 0 failed allocations, VU1 active (map arena 19 943 / 21 504 KiB). `mp_convoy`, `mp_citystreets`, `mp_bloc`, `mp_crossfire`, `mp_overgrown`, `mp_countdown` and `mp_creek` also load with VU1 active. `mp_carentan` (8.5 MiB render pack) still does not fit: its VU1 streams fail ("EE path only"), 20 FPS on the CPU path.

mp_carentan (PCSX2, 2026-12-07): with the default converter settings (222 806 triangles) the VU1 streams do not fit. Converting it with `COD4PS2_MIN_TRI_AREA=30` (drops triangles smaller than 30 square units; 146 415 triangles remain, so small props lose detail) gives a 6.7 MB render pack, a map arena peak of 19 200 / 21 504 KiB, 0 failures and VU1 active at 20 FPS in the spawn view. The default minimum is 0.25; the knob only exists in the converter (`render.rs`) and changes nothing unless set.

All maps with occlusion data, smooth vertex light and the corrected bake (PCSX2, 2026-12-08), map arena KiB used of 21 760 after the world load, 0 failed loads, VU1 active on all 20: backlot 18 335, bloc 19 512, bog 7 268, broadcast 13 396, carentan 21 014, cargoship 13 817, citystreets 20 186, convoy 21 601, countdown 20 250, crash 11 954, creek 17 495, crossfire 18 035, farm 16 515, killhouse 7 874, overgrown 20 394, pipeline 19 160, shipment 3 835, showdown 12 623, strike 21 561, vacant 8 975. Tightest: Convoy 159 KiB free, Strike 199 KiB. Perm arena of 3 200 KiB: highest is Showdown at 3 175.

## First-person weapon (2026-12-07, PCSX2)

- Arenas (figures at that step; see the next section): perm grew to 2,560 KiB and tex shrank to 256 KiB (only the 48 KiB of placeholder textures use it); total 25,344 KiB. Boot log: 30,763 KiB above the image, 5,419 KiB left after the arenas (4,096 KiB is the required headroom).
- Perm arena holds the weapon mesh buffer (544 KiB), the projected vertices, the cached drawing list and two 64 KiB sound staging buffers; 1,955 of 2,560 KiB used on `mp_crash`, no failed allocations.
- Largest converted files: mesh 555,520 bytes, sound clip 21,264 bytes. Sound clips are copied to SPU2 memory when the weapon changes.
- GS VRAM: 192 KiB reserved before the world textures. Large maps have that much less texture room (`mp_crash`: 3,866 of 4,096 KiB used, 94 of 126 textures resident).

## Other players (2026-12-07, PCSX2)

- Perm arena is 3,520 KiB (total 26,304 KiB). Boot log: 30,729 KiB above the image, 4,425 KiB left after the arenas, 329 KiB more than the required 4,096.
- Perm holds a 704 KiB buffer for the map's player file (535 to 660 KB) and the projected vertices; 2,801 of 3,520 KiB used on Shipment, no failed allocations.
- Muzzle flash and death frames (later the same day) raised perm to 3,584 KiB (total 26,368 KiB) and the player file buffer to 768 KiB; the largest player file is now 717,500 bytes. Boot log: 4,341 KiB left after the arenas (30,709 KiB probed), 245 KiB more than required.
- GS VRAM: 128 KiB reserved; 3,070 of 4,096 KiB used on Shipment. `mp_crash` and the other large maps were not re-run with this reservation.

## Low-resolution stand-in textures (2026-12-07, PCSX2)

- VRAM in use on the large maps stays at about 3,840 of 4,096 KiB: the stand-ins come out of the same budget as full textures.
- Perm gains one byte per vertex of the largest batch.

## Receive thread and visible-batch lists (2026-12-07, PCSX2)

- Static data added: 24 KB of datagram slots and an 8 KB thread stack; two 64 KB visible-batch lists (one was 16 KB on the stack).
- Boot log: 30,496 KiB probed, 4,128 KiB left after the arenas, only 32 KiB above the required 4,096. The next feature that needs static memory has to take it from an arena or free something.

## Props (2026-12-07, PCSX2)

- Arenas: perm 3,200 KiB, map 21,888 KiB (total unchanged, 26,368 KiB). Boot log: 4,120 KiB left after the arenas, 24 KiB more than required.
- The collision pack no longer carries static-model placements (up to 616 KB; nothing on the PS2 read them).
- Map arena with collision-only props, of 21,888 KiB: Convoy 21,426 (half prop budget; with the full one the VU1 streams did not fit), Strike 21,186, City Streets 20,096, Shipment 3,801.
- A run of all 19 maps before the collision-only change (more props) loaded every map; only Convoy lacked memory for VU1.

## 2026-12-07: culling table, tex arena (PCSX2)

- tex arena 192 KiB (was 256) so the boot headroom stays above 4,096 KiB with libdebug linked: probe 30,453 KiB, arenas 26,304 KiB, 4,149 KiB left.
- The culling records (24 B per world batch plus 16 B per 16 batches) replace the 16 B bounding sphere per batch. Perm use after loading: Carentan 3,088, Strike 3,078, Bloc 3,059, Crossfire 3,051, Convoy 3,049 of 3,200 KiB. Map arena: Convoy 21,232, Strike 20,993, Carentan 20,663, Bloc 19,067, Crossfire 17,636 of 21,888 KiB. No failed allocations on these five.

## 2026-12-07: menu and server browser (PCSX2)

- The menu, profile and browser grew the program image. Map arena 21,760 KiB (was 21,888); boot log: probe 30,349 KiB, arenas 26,176 KiB, 4,173 KiB left (4,096 required).
- Browser statics: 128 listed servers, 512 queried addresses, a 12 KiB master reply buffer and a 12 KiB thread stack.
- Map arena after loading: Convoy 21,232, Strike 20,993 of 21,760 KiB, no failed allocations. Convoy leaves 528 KiB.
- Two browser lists (`noauth.txt`, up to 32 addresses): arenas unchanged. Boot log of a build with the change plus a temporary capture hook: probe 30,343 KiB, 4,167 KiB left. Heavy maps were not re-measured.
- CoD4x join and CONNECT TO IP (2026-12-07): arenas unchanged; the game state is parsed as it arrives, so no buffer holds it. Boot log of the final build: probe 30,331 KiB, 4,155 KiB left (4,096 KiB required, so 59 KiB spare). Heavy maps were not re-measured.
- CoD4x messages (2026-12-07): the code tables are 5 KiB static and the join structure grew by about 1 KiB; message fragments are joined in the idle cod4-decomp buffer. Boot log of the final build: probe 30,320 KiB, 4,144 KiB left (48 KiB spare). Heavy maps were not re-measured.
- CoD4x match (2026-12-07): tex arena 128 KiB (was 192 in this build line) to pay for the larger image and statics (field tables 4,200 B, weapon names 3 KiB, decoder state); entity baselines and the stats block use the idle cod4-decomp message buffers (32 KiB and the fragment buffer). Boot log of the final build: probe 30,286 KiB, arenas 26,112 KiB, 4,174 KiB left (78 KiB spare). Without the cut the boot check refused to start. Heavy maps were not re-measured.
- CoD4x delta snapshots (2026-12-07): no new memory but code. In the match, netchan messages are joined in the first 16 KiB of the idle cod4-decomp fragment buffer and the next 40 KiB (up to the stats block) hold recent snapshots, about 6 KB each. Boot log: probe 30,280 KiB, arenas 26,112 KiB, 4,168 KiB left (72 KiB spare). Heavy maps were not re-measured.
- CoD4x kill feed, scoreboard and view clock (2026-12-07): a few dozen bytes of statics and code. Boot log of a build with these plus a temporary input hook: probe 30,265 KiB, arenas 26,112 KiB, 4,153 KiB left (57 KiB spare). Heavy maps were not re-measured.

## 2026-12-07: HUD art (PCSX2)

- EE: `ui.hud`'s palettes and tables, 18 KiB, in the permanent arena; one 4 KiB read buffer for weapon pictures. The 96 KiB atlas is read through the frame scratch arena at each upload. (Keeping the atlas resident, 114 KiB in all, left `mp_showdown` too little of the permanent arena and it did not load.)
- `mp_showdown` after that change (PCSX2): perm 3,145 of 3,200 KiB, map 12,408 of 21,760 KiB. 55 KiB of perm is the margin; the other large levels were not rerun with it.
- Boot probe 30,226 to 30,244 KiB, arenas 26,112 KiB, 4,114 to 4,132 KiB headroom left (4,096 required). **Very little room is left**: a few tens of KiB more code or static data will need an arena reduced.
- VRAM: atlas 96 KiB, 128 palettes 32 KiB, 6 weapon-picture slots, allocated at first use in the space left free above the world's textures (3,839 KiB in use on `mp_pipeline` before them), re-uploaded after a map change.

## 2026-12-07: camouflage and gunfire (PCSX2)

- Boot probe 30,216 KiB, arenas 26,112 KiB, 4,104 KiB left: **8 KiB above the 4,096 required**. The next static growth needs an arena reduced.
- Permanent arena: view model file buffer 544 to 560 KiB (the largest weapon with its camouflage part split off is 573 KB). On `mp_showdown`, last measured at 55 KiB spare before this, about 38 KiB should remain; not rerun.
- Camouflage patches are read through the frame scratch arena (under 23 KiB). Gunfire: 32 distinct clips, about 440 KiB of SPU2 memory, loaded at boot.
- Disk: 449 camouflage patches, 6.8 MB.

## Fade state (2026-12-07)

One byte per render batch and three per prop placement in the permanent arena: mp_crossfire 3,087 to 3,097 KiB of 3,200 (PCSX2). mp_showdown, the tightest level, was not rerun.

## Sprint data (2026-12-07)

View model file buffer 560 to 568 KiB (largest weapon 577,280 B). With the fade state, mp_showdown should have about 20 KiB of permanent arena left; estimated, not rerun.

## Server list, USB and MMCE drivers (2026-12-07, PCSX2)

- Replacing the master-list browser with the saved list: code 2.1 KB smaller, static data 30.2 KB smaller.
- USB and MMCE support: nine embedded IOP modules (163 KB) plus fileXio and the debug console on the EE side; the image grew about 214 KB.
- In a running match at the old 4 MiB headroom, 816 KiB of the heap had never been used. `HEAP_HEADROOM` is now 3,584 KiB.
- Boot probe 30,046 KiB, arenas 26,112 KiB, 3,934 KiB left. Free heap in a match was not measured again; about 630 KiB is expected.

## Background file reader (2026-12-08, PCSX2)

- Static data added: a 16 KiB thread stack and a 24 KiB camouflage patch buffer (the patch no longer goes through the frame scratch arena).
- Boot log of a build with this change plus a temporary test hook: probe 29,981 KiB, arenas 26,112 KiB, 3,869 KiB left (3,584 required). Free heap in a match and the heavy maps were not re-measured.

Speed fixes (2026-12-08): no new arena memory. The chains of one frame's passes are now written one behind another into the same DMA tag array and constant blocks, so that one can be built while the previous one is drawn; they start over from the beginning, after waiting, when little room is left. The second microprogram adds about 1 KiB to the program image.

Triangle strips (2026-12-08, on by default): the VU1 vertex streams are about 40 % smaller (Crossfire 8443 KiB to 5124 KiB in the map arena, PCSX2).

Cluster culling data (PCSX2, 2026-12-09): 157 KiB on Backlot, 207 KiB on Strike (11,798 clusters), 186 KiB on Convoy, 16 KiB on Shipment, 18 bytes a cluster plus 2 bytes of counts, in the map arena. The strip scratch at the end of the arena is a little larger while loading and is free again afterwards. If the data does not fit, the clusters are still drawn, just not culled. Map arena after the world: Convoy 17,926 of 21,760 KiB, Strike 17,802.

Cluster triangle lists for the EE clip path (2026-12-09), 2 bytes a triangle of every clustered batch plus 4 bytes a batch: map arena after the world went from 17,926 to 18,265 KiB on Convoy and from 17,802 to 18,156 on Strike (of 21,760). Without room the lists are left out and the EE clips whole batches as before.

## Middle player body (2026-12-09)

The player file gains two bodies (the near ones simplified to about 900 triangles, 906-1,116 vertices), so files grow from 582-717 KB to 779-914 KB. The file buffer is 1,024 KiB (was 768), the ST/Q table for the VU0 path holds 9,200 vertices (was 7,300, 30 KiB more static data). To pay for it the permanent arena is 3,584 KiB (was 3,200) and the map arena 21,376 KiB (was 21,760). Loading checked in PCSX2 only: see OPTIMIZATION_REPORT.

World clip boxes (2026-12-13): 12 bytes per cluster and per 16 triangles of an unclustered batch, in the map arena. Backlot: 149,112 bytes
(12,426 boxes), replacing the prop-only groups; map arena 15,662 of 20,864 KiB. Optional: without room the EE looks at whole flagged clusters.

## Weapon packets (2026-12-13)

The 591 KiB cached drawing list is now two ready packets of 296 KiB each; projected vertices and camera positions are smaller too. Permanent arena use on `mp_countdown` went from 3,422,530 to
3,311,170 bytes (109 KiB less; PCSX2). The body list's 14 KiB static buffer is gone.
