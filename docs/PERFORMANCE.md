# Performance

Map view (PCSX2 only, 2026-12-06): mp_shipment mesh (53 956 tris in the pack) through the CPU path (EE transform + clip + gsKit flat triangles, no textures), spawn-point tour.
With the per-frame budget at 3 000 triangles, 1.6-2.1 k triangles are actually submitted and PCSX2 stays at 59.9 fps. Raising the budget to 8 000 (3-6 k submitted)
drops PCSX2 to 30 fps. These are emulator numbers: PCSX2 does not model the EE/GS timing faithfully, so they only show the CPU path is the limit, not what hardware does.
With RMS v3, back-face culling and the adaptive budget (PCSX2 only): steady 30.0 fps (33.4 ms) in the tour views at 1.9-2.5 k drawn triangles; scene phase 20.0-20.8 ms (cull 0.6-1.2, transform 3.6-4.6, triangles 14.5-15.5 of which gsKit list submission 1.2-1.4), flip 8.1-9.0 ms. Phase times are EE cycles from COP0 Count as PCSX2 counts them; they are not hardware measurements.
Fine profile of the scalar triangle path (cycles per emitted triangle, 300 frames x 3 000): setup + cull 317, clip stage 137, projection 301, packet fill 481.

Textured (RMS v2, 96 PSMT8 textures, ST/Q triangles) at the same 3 000-triangle budget: 59.9 fps in light views, 41-45 fps averaged over 300 frames in busy ones (1.6-2.1 k submitted triangles, PCSX2 only).
Load (PCSX2, from `emulog.txt`): collision pack 8.0 ms read + 23.1 ms check + 2.3 ms validate; render pack (2.4 MB) 30.9 ms read + 103.1 ms check (CRC) + 4.7 ms validate; texture upload to VRAM is part of boot (about 1.6-1.7 s total from boot to first frame in the log).

M1, PCSX2 only: 512x448 NTSC field mode, 1228 tris, 59.9 fps / 16.7 ms (vsync-bound; says nothing about headroom). No hardware numbers.

VU1 world path (PCSX2 only, 2026-12-06, tour of mp_shipment spawns, 512x448): 16-34 k triangles per frame are submitted to VU1 (250-620 batches, 0.9-1.8 k chunks of 24 triangles) plus 0.3-0.7 k on the EE path. Overlay readings: EE scene phase 11-15 ms (cull 1.1-1.7, transform 1.0-1.3, EE triangle path 3.6-7, VU1 submit + wait 0.6-1.1), flip 0.2-15 ms (large near walls make the GS-side wait grow), frames 20-34 ms (30-50 fps in the overlay, 30.0 in the log counter). For comparison the scalar EE path managed 2-2.5 k triangles per frame at 30 fps. These are emulator numbers: PCSX2 neither models VU1 cycle counts nor GS fill rate faithfully, so they show the path works and the EE is no longer the limit, not what hardware does. Hardware numbers: none.

With the offline playable-area cull and RMS v5 (PCSX2 only, 2026-12-06): 26 775 triangles in the pack (54 185 before the cull), 758 batches; the tour holds 59.9 fps (vsync-bound, so no headroom figure) in most views with 5-20 k triangles per frame through VU1; the overlay showed 49-56 fps in the busiest views, scene phase 7-13 ms, map arena 4 534 KiB, VRAM 2 539 KiB. Emulator numbers only; no hardware numbers.

With the player-bounds cull (16 752 triangles, 320 batches; PCSX2 only, 2026-12-06): the tour holds 59.9 fps (vsync-bound) in nearly all views (one dip to 52 fps in 8 captures), scene phase 5-11 ms, 175-200 VU1 batches / 12 k triangles in busy views. Emulator numbers only; no hardware numbers.

## 2026-12-07: visibility, clipping and chain building (PCSX2 only, five bots, spawn view)

| map | before | after | world draw, EE (after) |
|---|---|---|---|
| mp_strike | 20 FPS | 30 FPS | 21.6 ms |
| mp_convoy | 20 FPS | 30 FPS | 21.8 ms |
| mp_crossfire | 20 FPS | 30 FPS, with dips (26 FPS averaged over some 300-frame windows) | 18.1 ms |
| mp_citystreets | 30 FPS | 30 FPS | 4.1 ms |

Strike camera tour, no server: 24.8-30 FPS before, 30 FPS in every window after; scene time 21.7-28.6 ms before, 17.2-24.4 ms after.

"Before" is the build with correct VU1 back-face culling but none of the following:
- Batches are ordered along a space-filling curve at load and culled in clusters of 16.
- The EE clip pass rejects triangles wholly outside the view from per-vertex bits before building them; an unused square root per triangle is gone.
- The VU1 "whole batch safe" test uses the box centre and extents instead of eight corners.
- The mip bias logarithm is taken once per view; decals are ordered by counting passes instead of qsort.

The log line `world: ... ms (cull, chain, clip xform, clip tri, props)` (every 300 frames) gives the split.

## 2026-12-08: bilinear instead of trilinear mip filtering (tried, not adopted)

A test ELF sampled one mip level instead of blending two on the VU1 world path. The maintainer reported that it seemed to run worse on a PS2 Slim; no frame times were recorded and the cause is not known. Trilinear filtering stayed the default at first.

Same day, later: both are now a menu choice (OPTIONS, TEXTURE FILTER), so that they can be compared in one spot on a console. It applies to the mip-mapped world and props; players, the weapon and the near-plane fallback path are unchanged.

## 2026-12-08: timing panel and first console breakdown

Console, from the maintainer's photo of the full overlay (build 0.0.3, so before occlusion culling; mp_crossfire, indoor; some digits blurred): 15.5 FPS, 64.5 ms a frame, 58.1 ms scene phase, of which about 27.7 ms EE waiting for VU1, 6.0 clip transform, 2.7 cull, 2.2 clip triangles.

The code shows that the EE, VU1 and GS largely take turns: `vu1_send` waits until VU1 and the GIF are idle after every pass, and each world batch starts with a VIF `FLUSH`. Which of VU1 and the GS fills that wait is not yet known.

`DEBUG OVERLAY` now has four settings. `FULL` is the old overlay. `TIMING` shows milliseconds per part, averaged over 60 frames. `NO PIXELS` is the same panel with the scene scissored to 2 x 2 pixels: VU1 and the GS receive the same triangles but fill almost nothing, so a large drop in `WAIT VU` means pixel filling is the limit, and little change means VU1 or geometry transfer is. In both timing settings the solid-batch limit stops adapting, so that two readings compare the same work; it stays wherever it was when the setting was chosen. `NO PIXELS` is never restored at boot.

Also changed, with an unchanged picture in one PCSX2 pose: the weapon's depth clear is drawn in 32-pixel strips (not exercised by that capture, which has no weapon) and the HUD's side lookup no longer searches the server strings for every icon. Neither effect has been measured.

## 2026-12-08: five speed fixes (not yet timed on a console)

The first `TIMING` reading from the maintainer's console (0.0.6-dev, outdoor view in a match, not a controlled pose): 67.3 ms a frame, 14.9 FPS; world 39.7 of which 26.4 waiting for VU1; clipping 5.8, chain building 3.3; **player visibility checks 16.9** although no player was drawn; vertical sync wait 5.7. The cache flush read 0.0, so it was left alone.

Five fixes, each of which had a switch in `OPTIONS` while they were tried (removed for the 0.0.6 release, where they are always on):

1. **Players.** Players that `players_draw` would reject as off screen are no longer line-checked, and the remaining checks run a line at a time while the EE waits for VU1. `TRACE a(b)` shows the total and the part done inside the wait.
2. **Setup.** Solid batches are grouped by material within runs of 96 of the nearest-first list; a batch with the same GS state as the previous one sends no state packet and waits only for the microprogram (`FLUSHE`), not for its drawing (`FLUSH`). In one PCSX2 view of mp_crossfire, 712 of 1,026 solid batches then followed one of the same material, against 52 before. The screen clear uses 32-pixel columns.
3. **Overlap.** `vu1_send` is split into kick and wait. The next pass's chain is built behind the one in flight, and the wait for the last one happens after players, weapon and HUD have been queued (`END` on the panel). Anything that sends to the GS by another path waits first.
4. **Clipping.** The EE path uses the colours built at load, clips only against planes that a corner is outside, and works out texture coordinates only for corners it uses.
5. **VU1.** `vu1_world_fast.vsm` does the same arithmetic with paired instructions and skips the fade for batches without one: 134 instruction pairs against 150, and by count about half the cycles for a kept triangle. This is a count from the source, not a measurement.

Checked in PCSX2: with every switch off, one view matched 0.0.5 pixel for pixel. Over nine views on mp_crossfire, mp_strike, mp_convoy and mp_citystreets, fix 5 alone changed no pixel; with all five on, at most 78 pixels in a view differed by more than one colour step. A stand-in test of 24 players gave the same picture with fix 1 on and off. A short match on a local server (spawn, weapon switch, firing) ran with all five on without a VU1 timeout.

What PCSX2 can and cannot say: it shows whether the picture changed. It does not time the EE, VU1 or GS reliably, and it does not model the ordering and cache behaviour a console may show for fixes 3 and 5. No speed figure is claimed for any of these.

Not done from the research: keeping a second chain so that whole frames overlap (does not fit the tight maps' memory), triangle strips (converter and microprogram work), VU0 for the clip path's transforms.

Console, all five fixes on, NO PIXELS (maintainer photo, mp_crossfire in a match, one digit of the frame time unreadable): 19.5 FPS; logic 3.0, world 30.5 (cull 1.6, chain 5.8, clip 4.8, props 1.2, other 5.1, waiting for VU1 8.5), gun 1.9, HUD 1.3, vertical sync wait 14.0, 1,198 batches. Player checks 3.2, all inside the waits. There is no reading with the fixes off from the same spot, so the gain is not quantified.

## 2026-12-08: draw lists and sorting (switches 6 and 7, not yet timed)

6. **Lists.** The DMA tags and per-batch blocks of the world chain are written through the uncached accelerated segment, so that no cache line is fetched only to be overwritten. The vector maths stays on the EE FPU: moving it to VU0 was left out, as it would change results in the last bits and the memory writes are the part expected to cost most.
7. **Sorting.** Materials are grouped in one pass (chains per material) instead of an insertion sort, and a material's GS setup is worked out once per run of its batches.

PCSX2 does not model the data cache, so it cannot show the gain of 6, nor a coherency mistake in it: only a console can.

## 2026-12-08: triangle strips on VU1 (switch 8, not yet timed on a console)

`src/renderer/strip.c` turns each batch into triangle strips when a level is loaded (no converter change); `vu1_world_strip.vsm` transforms and writes each vertex once and uses the XYZ2 ADC bit for what it does not draw. Blended surfaces keep their list order. Measured on the desktop and in PCSX2:

- 1.81 to 1.88 vertices a triangle (a list has 3.00) on Shipment, Crossfire, Strike, Convoy and City Streets.
- Crossfire vertex streams: 8443 KiB as lists, 5124 KiB as strips.
- Crossfire load: about 1.05 s longer in PCSX2 (1.25 s from the texture upload to the finished streams, 0.2 s with lists).
- Five fixed views: lists and strips differ by one colour step at most in three, and by more than that in 3 and 12 pixels in the other two. A match on a local server ran with strips on without a VU1 stop.

Unlike the list program, culled vertices are still written to the GS packet (without drawing), so the GIF traffic does not shrink as the vertex count does. Whether the frame gets shorter has to be timed on a console: PCSX2 does not show VU1 or GIF cost reliably. The switch for it was removed for the 0.0.6 release; strips are always on.

Bilinear became the default on 2026-12-08: the maintainer, comparing the two on a PS2 Slim, reports that it is faster. No frame times for the two were recorded. This takes back the earlier report of it running worse.

## 2026-12-09: nothing dropped in front of a player

To save time the world draw leaves out distant surfaces, small props and far cut-outs (fences, foliage). A player behind one showed through it. Now anything whose box (props: sphere) touches a line of sight to a player, from the camera to just short of the back of the body, is drawn even when it would have been dropped, at once and outside the budgets, so the depth test hides exactly the covered body parts. The line is as thick as the pose: 0.5 m across and 1 m up standing or crouching, 1.3 m by 0.5 m prone. Players found hidden behind solid walls the frame before are skipped (one frame of lag when one steps out). Dead players, blended layers (glass, decals) and anything past the 150 m draw distance are not covered.

Checked in PCSX2 in one view of mp_crossfire with 9 stand-in players and the draw limits made tight: 418 player pixels, the same as with nothing dropped; 26 pixels showed through without the change. The surfaces brought back covered 1,819 pixels. Not checked: prone players, several views, heavy maps, frame time. Worst case by count: the forced ones are a subset of the dropped ones (about 3,300 of 68,000 triangles in the maintainer's Ambush photo, roughly 2 ms); typically far fewer. Not timed on a console.

## 2026-12-09: EE chain building (hardware optimization initiative, PCSX2 only)

Evidence that chain building was worth attacking: the maintainer's console NO PIXELS photo (see OPTIMIZATION_REPORT.md) had 5.8 ms of chain building in a world pass of 30.5 ms, with only 8.5 ms spent waiting for VU1, so with few pixels drawn the frame was EE-bound and just missed the 33.3 ms deadline (padded to 50 ms by the vertical sync wait).

Per-batch EE cycles in `vu1w_add_batch`, measured with COP0 Count in PCSX2 on a temporary counter (removed): about 1,290 cycles a batch before, split (after the first of the changes) into 433 for checks and state comparison, 419 for the batch's own constants, 109 for GS state and run constants, 325 for tags. Changes, all producing the same chain contents:

- the GS state packet (7 qwords) and the five run constants (905..909) are written and sent only when they differ from the previous batch's in the same chain; every batch still sends its own five (900..904). in one 300-frame Crossfire window 436,001 batches were added and the two "same as the previous batch" tests (GS state, run constants) held 605,748 times out of a possible 872,002;
- state and key comparisons are 64-bit word compares instead of `memcmp` calls and a zeroed struct;
- DMA tags are written with one local pointer and two doubleword stores each, with no stack temporaries;
- the chunk count uses compile-time divisors (the only integer divide in the function).

Result (PCSX2, mp_crossfire tour windows, same batch counts within 3%): chain time per batch 5.2 us before, 3.5 us after (world pass 17.8 -> 15.6 ms in the busiest window; chain 7.5 -> 5.1 ms for about 1,450 batches). `compare_shots.py` on three fixed poses of mp_crossfire and three of mp_strike: 0 differing pixels. No console number exists for this change.

A variant that wrote each qword with one `sq` (PCSX2 showed `VU1 STOP` on the first chain) was dropped; GCC would not emit `sq` for 128-bit copies by itself, and it is not known whether the stop is a PCSX2 limitation or a real bug, so the two-doubleword form stays.
