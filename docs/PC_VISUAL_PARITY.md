# Visual comparison protocol

The baseline here is the local PS2 renderer at 0.0.13. A lossless change must preserve its RGB output. A matched PC 1.7 frame is still needed to judge artistic differences. No PC match was captured during this sweep.

The [pacing follow-up](HARDWARE_BENCHMARKS.md#recovered-bursts-and-renderer-replay) compares identical camera turns and offline replay endpoints. The two recordings pass per-frame checks for submitted triangles, player triangle tests and clipping candidates. Playback omits the live HUD, effects and first-person view. It cannot certify complete multiplayer images or the PC reference.

For prop groups, 20 fixed captures, a steep floor pose and three turns preserved local endpoint RGB. The turn comparison includes the ordered EE candidate identities and clipping masks. It has no visibility into individual intermediate pixels. Use --clip-pruning only for this case, since the transform count is intentionally lower. This test makes no claim about the original PC rendering.

For the clipping change the native test compares 1,024 triangles or quads over all 32 plane masks against the original edge walk. It checks the count and exact ordered XYZUV data. The Dfinal and Epace PCSX2 sweeps preserved the RGB endpoints at all 20 spawn views. Dfinal also matched the steep Bloc pose. The additional turn test covers changes in visibility and clipping counts during motion. Its one screenshot is taken after the turn. This establishes no new match to PC artwork or motion. See [follow-up](HARDWARE_BENCHMARKS.md#ee-clipping-and-presentation-follow-up).

| Area | Current implementation and discrepancy | Next comparison |
|---|---|---|
| Static geometry | Quantized batches, clustered strips, baked cell visibility, EE clipping and adaptive distance limits. Earlier converter bounds and prop selection can omit scenery. | Check thin edges, windows, roofs and close walls. Sweep past cell boundaries and check cover with a second client. |
| Materials and texture detail | Indexed textures, CLUT, bilinear filtering, cutouts, ordered layers and fallback mips. Crossfire loaded 145 of 264 at selected size and 119 fallbacks. | Measure sign and surface clarity versus projected area and actual GS allocation. Preserve cutout alpha, repeat and decal order. |
| Lighting | Smooth baked tint and static gain. The reader exposes lightmap UVs and paired images. Existing optional vertex samples can smear illumination across sparse triangles. | Test chart-aware offline sampling against indoor and outdoor reference poses. Avoid multiplying already lit colors twice. |
| Dynamic models | Several body LODs, VU0 transforms, visibility traces, first-person cached draws and partial motion reproduction. | Compare identical team, stance, animation phase, aim, sight alignment and occlusion. Record the exact snapshot or mark phase as unmatched. |
| Effects and interface | Limited blend modes and effect approximations, deliberate HUD differences | Review transparent layers, smoke over moving silhouettes, text contrast and HUD placement separately. |

The 4 MiB GS limit and current CT16 quantization constrain comparisons. Specific residency policies, coverage, vertex illumination, animation and 512×448 mode are implementation choices. The framebuffer readback omits display deinterlacing and analog filtering.

1. Retain locally obtained reference frames outside version control. Record map, exact eye coordinates and angles, horizontal FOV (65° offline), 4:3 display aspect, lighting, models, animation and HUD state. Use the same view file and build settings for each PS2 capture. Reject mismatched poses before scoring.
2. Run `python scripts/compare_shots.py A B --strict` on matching TGA folders. This checks all RGB bytes, filenames and dimensions. Use `--heat build/shots/heat` to locate errors. The older one-step tolerance is unsuitable for exact claims.
3. With Pillow and NumPy installed, run `python scripts/pc_parity.py PC.png A/shot00.tga B/shot00.tga build/shots/review.png`. Input PC imagery must already match 4:3 framing. The script filters it to 512×448 and reports unweighted RGB mean absolute error, luma edge error and mean 8×8 block SSIM. The PNG restores 4:3 for review, from left to right PC, A and B. This SSIM variant uses non-overlapping blocks and population variance.
4. Review silhouettes, occlusion, seams and materials visually. Better average similarity cannot excuse a missing wall. Use repeated gameplay captures for motion. The PC workflow was exercised on synthetic test inputs only.
