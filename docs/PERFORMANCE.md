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

A test ELF sampled one mip level instead of blending two on the VU1 world path. The maintainer reported that it seemed to run worse on a PS2 Slim; no frame times were recorded and the cause is not known. Trilinear filtering stays.
