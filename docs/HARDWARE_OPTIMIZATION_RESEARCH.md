# Measure first, then trim PS2 renderer stalls

**Status: research notes, no hardware measurements.** Everything below comes from documentation, vendor slides, emulator source, third-party anecdotes and inference. No number here was measured on a PS2 Slim. PCSX2 figures, where mentioned, are emulator-only and PCSX2 does not model caches, the VIF1 DMAtag-mismatch error (ER0), DMA slice timing or FIFO back-pressure faithfully ([PS2Build optimization guide](https://ps2build.dev/guide/optimization)).

## Bottom line

CoD4PS2 already has the large structural wins: VU1 strips with ADC, offline PVS, 16-cluster batching, material grouping, overlapped chain building, UCAB tag writes. The notes found no single hardware trick likely to unlock 30 fps on its own. The least risky next steps are **instrumentation and state-change reduction**, not microcode tuning. Peak GS fill is probably not the limit: a full 512x448 layer is 229,376 px, which is about **0.19 ms at the 1.2 Gpix/s textured peak** (inference from [GS User's Manual](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf) figures), so 3-4x overdraw stays under 1 ms at peak. The more plausible limits are GS texture page and cache misses, per-batch GS state changes (one third-party hardware case lost about 2.1 ms to 206 TEXFLUSH prefixes, [LESSONS_LEARNED](https://raw.githubusercontent.com/4kbyter/ps2docs/main/LESSONS_LEARNED.md)), VU1 latency stalls and EE chain-feed cost. Nothing in the notes says which of these dominates on a Slim, so the top-ranked entry is to find out.

Ranking below is by expected benefit divided by risk (judgement, not measurement). Techniques that cannot meet "no visual quality loss" or that the notes found unhelpful are listed last, in the rejected section.

Evidence tags used in every entry: **[DOC]** documented hardware or SDK source (ps2tek, Sony GS manual, ps2sdk/gsKit code); **[VENDOR]** Sony SCEE 2002 slides ([PS2Optimisations.pdf](https://lukasz.dk/files/PS2Optimisations.pdf)); **[EMU]** PCSX2 source read for behaviour; **[ANEC]** third-party hardware anecdote, unverified; **[INF]** inference from the notes, not sourced.

## Ranked optimization entries

### 1. Frame-timing instrumentation with GS FINISH timestamps
- **Mechanism:** GS FINISH (register 61h) raises a CSR flag and an interrupt; a handler can timestamp it and post a semaphore. EE Timer or COP0 Count (about 294.9 MHz) stamps submit, FINISH and vblank times. [DOC] ([gsKit gsCore.c](https://raw.githubusercontent.com/ps2dev/gsKit/master/ee/gs/src/gsCore.c), [PS2Build](https://ps2build.dev/guide/optimization), [ps2tek](https://psi-rockin.github.io/ps2tek/))
- **Why CoD4PS2:** separates GS-bound from EE-bound frames, which decides whether every other entry matters. A deadline miss snaps to the next vblank (20 fps at 3 fields) [INF].
- **Already used:** unknown. gsKit's default flow spin-waits on CSR VSync and waits for the previous frame's FINISH ([gsCore.c](https://raw.githubusercontent.com/ps2dev/gsKit/master/ee/gs/src/gsCore.c)). Whether CoD4PS2 uses interrupt-driven FINISH is not established.
- **Risks:** GS interrupt line stays asserted while any unmasked CSR bit is set; a handler must loop and clear all CSR bits or it can hang [ANEC] ([LESSONS_LEARNED ch. 20](https://raw.githubusercontent.com/4kbyter/ps2docs/main/LESSONS_LEARNED.md)).
- **Memory:** a few KiB of per-frame log ring.
- **Visual impact:** none.
- **Benchmark:** per frame record build-end, FINISH, flip, vblank index; report % frames at 2 fields vs 3, longest streak, on the three heaviest maps. PCSX2 first (labelled), then hardware.
- **Hardware required:** yes for meaningful numbers.

### 2. GS state-change reduction: second register context, minimal TEXFLUSH, CLUT cache
- **Mechanism:** PRIM.CTXT selects one of two register contexts so interleaved state flips by one bit. TEXFLUSH is needed only after host/local uploads, CLUT loads or sampling drawn data. TEX0.CLD modes 4/5 load a CLUT only if CBP changed, and CSA packs several 16-entry CLUTs in the 1 KB CLUT buffer (CSM1 only). [DOC] ([GS manual 3.4.2, 3.4.7](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf), [ps2tek GS textures](https://psi-rockin.github.io/ps2tek/#gstextures))
- **Why CoD4PS2:** the notes' only hardware A/B recovered about 2.1 ms of GS wait by cutting 206 per-frame TEXFLUSH+settings prefixes via the second context and one compound XGKICK [ANEC]. TEXFLUSH is reported as a drain point (observation, not in the manual text found). CoD4's many materials with palettised textures fit this pattern [INF].
- **Already used:** material grouping and FLUSHE for same-state batches exist. Whether TEXFLUSH is emitted only when needed, whether context 2 is used, and whether CLD 4/5 is used are not established.
- **Risks:** low to medium. Second context must not be overwritten by library clears (ps2gl's glClear overwrites context 2 [ANEC]). The project already requires `ClutStorageMode` 0.
- **Memory:** none or a few hundred bytes of chain.
- **Visual impact:** none if state is equivalent.
- **Benchmark:** count TEX0/TEX1/CLAMP/MIPTBP/TEXFLUSH writes per frame first; then A/B (TEX0+TEXFLUSH each batch) vs (TEX0 only where CBP unchanged) vs context-2 alternation; compare GS FINISH time.
- **Hardware required:** yes (PCSX2 will not show drain cost).

### 3. DMA chain alignment and tag consolidation
- **Mechanism:** the DMAC moves data in 8-qword slices; Sony states aligning REF source data on an 8-qword (128 B) boundary raises DMA speed 30-40% and says to limit DMA tags. [VENDOR] ([SCEE slides](https://lukasz.dk/files/PS2Optimisations.pdf)). DMA tags have 16-byte alignment only ([ps2tek chain mode](https://israpps.github.io/ps2tek/PS2/DMAC/Chain_mode.html)).
- **Why CoD4PS2:** the chain references static per-cluster strip data; making each REF source 128 B aligned and merging adjacent same-material REFs costs only converter layout work [INF].
- **Already used:** DMA tag writes via UCAB and bounded chain arrays exist; alignment of REF sources and tag count per frame are not established.
- **Risks:** low. Padding wastes some arena bytes (up to 127 B per source; at thousands of sources that is a few hundred KiB, inference).
- **Memory:** pad cost as above, against a 21 MiB arena.
- **Visual impact:** none.
- **Benchmark:** per pass, D1_CHCR.STR 1-to-0 time via COP0 Count against qwords and tag count; variants (a) current, (b) 128 B aligned sources, (c) merged tags. The 30-40% figure is Sony's, for aligned REF transfers, not a measured figure for this renderer.
- **Hardware required:** yes; PCSX2 does not model slice timing.

### 4. EE culling-data layout: hot/cold split, anti-aliasing pad, 128-bit bitset ops
- **Mechanism:** the EE D-cache is 8 KiB, 2-way, 64 B lines, with least-recently-filled replacement and about 40 EE-cycle main-RAM latency. Arrays whose sizes are multiples of 4 KiB collide. [DOC] ([ps2tek COP0 caches](https://israpps.github.io/ps2tek/PS2/EE/COP0Caches.html)). PS2Build measured 3.7x-7x from padding arrays by one 64 B line and about 6x from loop reordering, on a particle microbenchmark ([PS2Build](https://ps2build.dev/guide/optimization)).
- **Why CoD4PS2:** per-frame culling walks thousands of batches, far beyond 8 KiB, so it is miss-bound unless records are compact (16-32 B culling record, cold material data elsewhere) [INF]. LQ/SQ and MMI POR/PAND handle 128 bits of visibility bitset per op ([ps2tek](https://psi-rockin.github.io/ps2tek/)); whether GCC emits them for `u128` is not confirmed.
- **Already used:** unknown for layout. Offline PVS and 16-cluster batching reduce the item count.
- **Risks:** low. Pure refactor. Check disassembly before relying on MMI.
- **Memory:** neutral or slightly more (padding).
- **Visual impact:** none.
- **Benchmark:** COP0 Count (interrupts disabled, best of 16, three boots, up to 7% boot variance) around the cull loop, before and after.
- **Hardware required:** yes; PCSX2 does not model caches.

### 5. No-clip versus clip VU1 program variants selected per cluster
- **Mechanism:** MSCAL starts a program at IMMEDIATE*8, so one resident microcode image can hold several entry points; MSCAL waits for the VU to finish by itself. [DOC] ([ps2tek VIF commands](https://israpps.github.io/ps2tek/PS2/VIF/Commands.html)). VU1 micro memory is 16 KB.
- **Why CoD4PS2:** the EE already classifies clusters (frustum, near-plane fallback). A cluster fully inside a guard band and in front of the near plane can use a variant that skips CLIPW/FCAND/ISW.w per vertex [INF]. Guard-band scaling of the projection matrix is a documented practice ([vutut6](https://ps2-edu.tensioncore.com/vutut6/vutut6.html)).
- **Already used:** VU1 strip program with ADC and an EE near-plane fallback exist. Whether a clip-free variant exists is not established.
- **Risks:** medium. A wrong bounding box drops triangles (visible holes); ADC-based reject has to stay for off-screen far triangles unless guard band proves safe.
- **Memory:** micro-memory code duplication, a shared transform macro keeps it small; no extra main RAM.
- **Visual impact:** none if classification is conservative.
- **Benchmark:** VU1 cycles per cluster (PCSX2 VU debugger is not hardware-accurate, label it); GS FINISH time on a fixed camera path.
- **Hardware required:** yes for final numbers.

### 6. Pack mip chains into few GS pages (only matters with trilinear on)
- **Mechanism:** a trilinear fetch reads two levels; mip levels in different 8 KB pages cause multiple texture-cache reloads. Sony: "keep mip-maps in the same page". [VENDOR] ([SCEE slides](https://lukasz.dk/files/PS2Optimisations.pdf)). The GS manual only says the inter-level filter "affects the drawing time", with no factor ([GS manual 3.4](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf)).
- **Why CoD4PS2:** a bilinear/trilinear option exists. One third-party project got a grazing-angle ground plane back to 60 fps by packing a 64x64 PSMT8 pyramid (L0-L3) in one page; the author warns larger RGBA32 pyramids span pages and the result is not universal [ANEC] ([LESSONS_LEARNED ch. 25, 33](https://raw.githubusercontent.com/4kbyter/ps2docs/main/LESSONS_LEARNED.md)).
- **Already used:** the trilinear option exists; mip placement is not established.
- **Risks:** medium. Converter and VRAM allocator changes; MIPTBP must be re-sent per bind.
- **Memory:** neutral if packed well; wasted space if small pyramids each take a page.
- **Visual impact:** none (same filtering).
- **Benchmark:** large textured floor, trilinear on, packed vs separate pyramid pages; GS FINISH time.
- **Hardware required:** yes.

### 7. Offline strip generation minimising emitted vertices including restarts
- **Mechanism:** the GS has no index buffer, so each strip vertex is physically sent and transformed; ADC-set vertices still cost transform and GIF traffic ([John Pile](https://johnpile.com/2008/02/04/adc-bit-and-the-playstation-2/)). meshoptimizer's stripify yields about 1.5-1.8 indices per triangle against 3 for lists ([meshoptimizer](https://github.com/zeux/meshoptimizer)).
- **Why CoD4PS2:** the objective is vertices emitted per triangle (near 1.0 plus restart cost), not vertex-cache ratio; the notes found no source confirming a PS2 post-transform cache [INF]. Moving stripification from load time to the Rust converter also removes load-time RAM temporaries.
- **Already used:** strips with ADC exist; whether they are built offline or in `strip.c` at load is described in the notes only as "load-time cost", unconfirmed.
- **Risks:** medium. Winding parity flips per strip triangle and must match the VU1 sign convention; clusters of 16 cap strip length.
- **Memory:** likely reduction (fewer duplicated vertices, no load temporaries).
- **Visual impact:** none if winding and ADC conventions are preserved.
- **Benchmark:** emitted vertices per triangle per map; load time; VU1 cycles per cluster.
- **Hardware required:** no for vertex counts, yes for time.

### 8. VU1 loop software pipelining (interleave two vertices, early DIV)
- **Mechanism:** FMAC latency is 4 cycles with interlock, DIV/SQRT 7, RSQRT 13; only one FDIV in flight; Q is not hazard-checked; MAC flags land four cycles late. [DOC] ([ps2tek](https://psi-rockin.github.io/ps2tek/)). Open VCL can unroll and interleave a loop ([Gamasutra procedural rendering](https://www.gamedeveloper.com/production/procedural-rendering-on-playstation-2)).
- **Why CoD4PS2:** a one-vertex-per-iteration loop exposes the CLIPW-to-FCAND wait and the DIV-to-WAITQ wait; interleaving fills the slots [INF]. A published VCL transform/clip/light loop ran 22 cycles per vertex, with the PS2 FAQ quoting 15-20 ([Gamasutra](https://www.gamedeveloper.com/production/procedural-rendering-on-playstation-2)). The notes found no citable figure below that range; any target is speculation.
- **Already used:** unknown how the current loop is scheduled.
- **Risks:** medium to high. Flag timing and Q timing are easy to get wrong; PCSX2 emulates the flag pipeline approximately.
- **Memory:** micro memory grows (an unrolled loop plus header/footer, size unmeasured).
- **Visual impact:** none if output is identical.
- **Benchmark:** diff output against the current program on a corpus of clusters, then VU1 cycles (PCSX2, labelled) and hardware FINISH time.
- **Hardware required:** yes; flag-timing divergence between PCSX2 and hardware is unverified.

### 9. VIF UNPACK vertex compression (arena and DMA-byte relief)
- **Mechanism:** VIF1 UNPACK expands V4-16, V3-16 (sign or zero extension), V4-8, V4-5 into VU memory at DMA time with no VU cost; UNPACK bit 15 adds TOPS ([ps2tek](https://psi-rockin.github.io/ps2tek/)). Sony recommends 3 qw per vertex and 16/8-bit packing ([SCEE slides](https://lukasz.dk/files/PS2Optimisations.pdf)).
- **Why CoD4PS2:** pressure is main-RAM arena (about 21 MiB) and DMA bytes, not VU memory (post-unpack size is unchanged) [INF]. The notes' 16 B per vertex in RAM versus 48 B unpacked is a note-author estimate.
- **Already used:** the notes assumed int16 inputs converted with ITOF; not confirmed against the code.
- **Risks:** medium. Several UNPACK formats in one chain add VIF headers; V4-8 and V4-5 bit layouts were not extracted (see Gaps).
- **Memory:** frees arena space; no VU memory change.
- **Visual impact:** none if precision matches the current quantisation; lower if colour is reduced to 5551.
- **Benchmark:** arena bytes per map, DMA bytes per frame, GS FINISH time.
- **Hardware required:** no for sizes, yes for time.

### 10. Pacing policy: vblank-gated flip, hysteresis, measured field period, PAL budget
- **Mechanism:** gsKit's flip waits on vsync then writes DISPFB2; a missed 2-field deadline displays the old buffer one more field ([gsCore.c](https://raw.githubusercontent.com/ps2dev/gsKit/master/ee/gs/src/gsCore.c); the 3-field consequence is the user's observation plus reasoning, not a primary source). NTSC 262 lines and PAL 312 lines per frame ([ps2tek EE timers](https://psi-rockin.github.io/ps2tek/)).
- **Why CoD4PS2:** frames 1-5% late become 50% longer. Options: hysteresis to a deliberate 3-field mode, measured vblank period (do not hard-code 16.67 ms), PAL budget about 40 ms for two fields (derived, assumes 147.456 MHz BUSCLK, unverified in the notes).
- **Already used:** an adaptive pacing scheme probably exists; details not established.
- **Risks:** low for measurement; medium for triple buffering.
- **Memory:** triple buffering costs one more 512x448 CT16 buffer = 458,752 B (448 KiB, 56 GS pages), inference from the project's format. Current CT16 x2 + Z16 = 168 pages; triple = 224 of 512 pages, leaving 288 pages (2.25 MiB) for textures against 344 pages today (inference arithmetic).
- **Visual impact:** none, but one more frame of latency.
- **Benchmark:** share of 2-field vs 3-field frames across policies, heaviest maps.
- **Hardware required:** yes.

### 11. Reduce VIF flush barriers
- **Mechanism:** FLUSHE waits for VU end only; FLUSH adds PATH1/PATH2 idle; FLUSHA adds no pending PATH3; MSCAL and MSCNT already wait for the VU; only MSCALF and FLUSH wait for PATH1/PATH2 ([ps2tek VIF commands](https://israpps.github.io/ps2tek/PS2/VIF/Commands.html)). A second XGKICK stalls until the first PATH1 transfer ends ([ps2tek](https://psi-rockin.github.io/ps2tek/)).
- **Why CoD4PS2:** a barrier before every MSCAL is redundant for VU-busy purposes; the only real hazard is overwriting VU1 data memory an XGKICK is still reading, which alternating output buffers can avoid [INF].
- **Already used:** FLUSHE for same-state batches and FLUSHE/FLUSH use exist.
- **Risks:** **high.** Whether "VU finished" includes an in-flight XGKICK is not documented in the notes. PCSX2 probably will not reproduce such a race, so corruption would show on hardware only.
- **Memory:** none, or a second output buffer in VU1 data memory (1024 qw total).
- **Visual impact:** none if correct, corruption if wrong.
- **Benchmark:** FLUSH+MSCAL vs FLUSHE+MSCAL vs MSCAL only; stress with many small back-to-back runs and compare frame hashes.
- **Hardware required:** yes, mandatory.

### 12. Chain-region reuse by VIF MARK fences instead of full idle
- **Mechanism:** MARK (cmd 07h) writes VIF1_MARK (10003C30h) when the VIF reaches it; MADR/TADR advance as the DMAC reads; a tag IRQ with CHCR.TIE stops the channel. [DOC] ([ps2tek](https://psi-rockin.github.io/ps2tek/), [ps2tek chain mode](https://israpps.github.io/ps2tek/PS2/DMAC/Chain_mode.html)). Patching a live chain is undocumented.
- **Why CoD4PS2:** overlapped building with bounded arrays already exists; fences would let the EE reuse a region as soon as the DMAC passes it, instead of an idle wait [INF].
- **Already used:** partially (overlapped building).
- **Risks:** **high.** Tag patching while the channel runs is a real race; PCSX2 timing will not expose it.
- **Memory:** smaller chain arrays possible.
- **Visual impact:** none if correct.
- **Benchmark:** EE idle-wait cycles (COP0 Count) around waits, ring vs current, plus a pixel-hash comparison under random EE delays.
- **Hardware required:** yes, mandatory.

### 13. VU0 macro-mode COP2 for frustum and AABB tests
- **Mechanism:** COP2 macro instructions (`lqc2`, `vmulaw`, `vmaddax`, `sqc2`) as in ps2sdk's `vector_apply`; VU0 4 KB code and data ([ps2sdk math3d.c](https://github.com/ps2dev/ps2sdk/blob/master/ee/math3d/src/math3d.c)). Tyra lists VU0 math and EE software clipping ([Tyra](https://github.com/rjoken/tyra)).
- **Why CoD4PS2:** plane tests for thousands of batches plus fallback vertex transforms [INF]. The notes found no measured speedup.
- **Already used:** unknown.
- **Risks:** medium. COP2 state across interrupts and VCALLMS is undocumented in the notes; keep the whole sequence in one asm statement or disable interrupts.
- **Memory:** none.
- **Visual impact:** none (float rounding could flip borderline culls, so keep conservative margins).
- **Benchmark:** 4096 AABB tests scalar vs COP2, warm and cold cache, COP0 Count, outputs equal.
- **Hardware required:** yes.

### 14. Scratchpad (SPR) staging for packet building or traces
- **Mechanism:** 16 KiB at 0x70000000, DMA channels 8 and 9, tag MADR/TADR can address SPR; Sony calls SPR DMA the best throughput ([ps2tek](https://psi-rockin.github.io/ps2tek/), [SCEE slides](https://lukasz.dk/files/PS2Optimisations.pdf)).
- **Why CoD4PS2:** only if UCAB tag writes prove slow in the build profile; they already avoid cache flush [INF].
- **Already used:** no (UCAB is the current path).
- **Risks:** medium. Ownership conflicts with ps2sdk users of SPR (loader stacks, libmpeg); check the link map.
- **Memory:** none in main RAM.
- **Visual impact:** none.
- **Benchmark:** build 4096 qwords of tags: UCAB vs SPR build plus SPR_FROM DMA, plus total time to the GS.
- **Hardware required:** yes.

### 15. Cache-maintenance hygiene (verify no residual SyncDCache walks)
- **Mechanism:** ps2sdk `SyncDCache` loops all 64 sets x 2 ways with INDEX ops and flushes only lines whose tag falls in the range, so cost is roughly fixed regardless of range size; `sceSifWriteBackDCache` issues one hit op per 64 B line ([ps2sdk kernel.S](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/src/kernel.S), [glue.c](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/src/glue.c)). Called with a UCAB alias, the range test never matches and it flushes nothing [INF from the asm].
- **Why CoD4PS2:** per-batch or per-small-packet `SyncDCache` calls would waste time; a UCAB-written chain needs none.
- **Already used:** UCAB tag writes exist; any remaining cached-written chain parts and calls are not established.
- **Risks:** low, but never mix cached and UCAB views of one buffer.
- **Memory:** none. **Visual impact:** none.
- **Benchmark:** time `SyncDCache` on 64 B and 8 KiB, `sceSifWriteBackDCache` at 1/16/64/128 lines, `FlushCache(0)` via COP0 Count.
- **Hardware required:** yes.

### 16. Compiler: whole-program LTO on GCC
- **Mechanism:** GCC `-O2 -flto` works on the console; LLVM LTO does not; no PGO ([PS2Build](https://ps2build.dev/guide/optimization)). `-O3` made one LLVM build 3x slower by unrolling.
- **Why CoD4PS2:** cheap A/B test; low expected gain [INF].
- **Already used:** unknown.
- **Risks:** low; watch the 16 KiB I-cache and R5900 FPU folding differences.
- **Memory:** code size may change. **Visual impact:** none if FPU behaviour is unchanged.
- **Benchmark:** frame time and COP0 Count on the cull loop. **Hardware required:** yes.

### 17. Free map-arena memory: drop the duplicate indexed mesh
- **Mechanism:** keep only the VU1-ready stream, and for clusters that may cross the near plane decode triangles from that stream (strip and ADC structure is recoverable) into a small EE clip path ([OpenGOAL notes](https://opengoal.dev/docs/porting-info/drawable_and_tfrag/basics): a separate near renderer does scissoring).
- **Why CoD4PS2:** saves the entire indexed mesh from the arena [INF]. This is a memory entry, not a speed one.
- **Already used:** no; the notes say the indexed duplicate exists for the EE near-plane fallback.
- **Risks:** medium. Fixed-point stream precision is acceptable for clipping; correctness of strip-to-triangle recovery with ADC restarts needs tests.
- **Memory:** frees up to the full indexed-mesh size (not measured in the notes).
- **Visual impact:** none if clipping output matches.
- **Benchmark:** arena bytes freed, fallback time per frame in near-geometry views.
- **Hardware required:** no for correctness.

### 18. Validation harness for the conservative visibility table (tooling, no runtime risk)
- **Mechanism:** render per-cluster ID buffers on the host from random off-grid poses; the visible set must be a subset of the baked set. This method is the notes' own proposal, no published tool was found [INF].
- **Why CoD4PS2:** any further culling (hysteresis, tighter cells) needs a false-negative check first. Quake-style PVS is conservative by design ([Sanglard](https://fabiensanglard.net/quake2/quake2_software_renderer.php)).
- **Already used:** offline occlusion/PVS exists; an ID-buffer validator is not established. `scripts/test_native.ps1` could host the EE-side agreement test.
- **Risks:** none at runtime. **Memory:** none. **Visual impact:** none (it prevents pop-in).
- **Benchmark:** zero violations over at least 100k samples on the heaviest map. **Hardware required:** no.

### 19. Texture uploads: batching and IMT, only if uploads happen mid-frame
- **Mechanism:** PATH2 uploads stall PATH1; PATH3 plus GIF IMT mode lets XGKICK continue; geometry and texture cannot be drawn and transferred at once. Measured upload speeds for 256x256: 32-bit about 1070 MB/s, 8-bit 785, 4-bit 380 ([SCEE slides](https://lukasz.dk/files/PS2Optimisations.pdf)). After an image transfer a Z-buffered pixel on the last-written page can write Z to an invalid address, with a documented workaround ([GS manual 4.2.4](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf)).
- **Why CoD4PS2:** relevant only if textures stream in during play; whether they do is not established. Arithmetic: 1 MiB of PSMT8 is about 1.3 ms, of PSMT4 about 2.8 ms (inference from Sony's figures).
- **Already used:** unknown. **Risks:** medium (sync with geometry is hard). **Memory:** none. **Visual impact:** none.
- **Benchmark:** 1000 uploads of 256x256 PSMT8 and 128x128 PSMT4, alone and between batches. **Hardware required:** yes.

## Considered and not recommended

- **GIF REGLIST output.** Halves vertex data in principle, but REGLIST has no ADC bit and raw register values would need extra VU conversion work; it conflicts with the existing ADC rejection ([ps2tek](https://psi-rockin.github.io/ps2tek/)). Notes call the risk high [INF].
- **Field rendering or INT=0 (halved vertical resolution).** Cuts fill but violates "no visual quality loss" ([gsKit PR 6](https://github.com/ps2dev/gsKit/pull/6) for the mechanism only).
- **Front-to-back sorting for the GS.** The GS has no early-Z; the one hardware study found sorting cost with no GS gain [ANEC] ([LESSONS_LEARNED ch. 25](https://raw.githubusercontent.com/4kbyter/ps2docs/main/LESSONS_LEARNED.md)). Rejected pixels still run the full texture path ([GS manual 3.7](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf)); reducing submitted geometry (already done by PVS) is the real saving.
- **Z-clear-free offset tricks.** No source in the notes; Z16 range halving would harm precision. The existing 32-px clear strips match Sony and ps2tek guidance (frame/Z 32x32); ps2tek lists double-half, interleaved and tall-sprite clears as alternatives, with no measured times ([ps2tek special effects](https://psi-rockin.github.io/ps2tek/#gsspecialeffects)).
- **Disabling the depth test via ZTE=0.** Prohibited by the manual; use ZTST=ALWAYS with ZMSK=1 ([GS manual 3.7.4](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf)).
- **Software PREF.** Whether it does anything on a real R5900 is unconfirmed; treat as untested.
- **Splitting wide triangles to 64 px columns.** Sony's advice is 32 px strips for 32-bit pages; whether it scales to CT16 pages is extrapolation only; benefit uncertain, costs VU time.

## Facts that correct common assumptions

- The R5900 **data cache is 8 KiB** (2-way, 64 B lines), the instruction cache 16 KiB; replacement is least-recently-filled, not LRU ([ps2tek](https://israpps.github.io/ps2tek/PS2/EE/COP0Caches.html)). [DOC]
- `SyncDCache(start,end)` is not a ranged line loop; it scans all 128 lines ([ps2sdk kernel.S](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/src/kernel.S)). [DOC, read from source]
- MSCAL/MSCNT already wait for VU completion; only MSCALF and FLUSH also wait for PATH1/PATH2 ([ps2tek](https://israpps.github.io/ps2tek/PS2/VIF/Commands.html)). [DOC]
- GS peak rates (16 px/clk untextured, 8 textured) already include Z test and alpha blend, so those are not separate fill costs at peak ([GS manual](https://raw.githubusercontent.com/4kbyter/ps2docs/main/GS_Users_Manual.pdf)). [DOC]
- A CT16 page is 64x64 px, CT32 is 64x32; the "32 px strips" advice came from 32-bit pages. [DOC/ANEC] ([LESSONS_LEARNED ch. 5](https://raw.githubusercontent.com/4kbyter/ps2docs/main/LESSONS_LEARNED.md))
- ADC-suppressed vertices still cost transform and GIF bandwidth; only the drawing kick is suppressed ([John Pile](https://johnpile.com/2008/02/04/adc-bit-and-the-playstation-2/)). [DOC]
- PATH1 > PATH2 > PATH3 in GIF priority; a second XGKICK stalls the VU until the first finishes ([ps2tek](https://psi-rockin.github.io/ps2tek/)). [DOC]
- VIF1_ERR.ME0 "should always be 1" per ps2tek, and PCSX2 does not implement ER0, so a mismatch stall would appear on hardware only ([ps2tek](https://psi-rockin.github.io/ps2tek/), [PCSX2 Vif1_Dma.cpp](https://raw.githubusercontent.com/PCSX2/pcsx2/master/pcsx2/Vif1_Dma.cpp)). [DOC, EMU]
- Mixed 16-bit colour with 24-bit Z corrupted on one hardware project while looking fine in PCSX2, a warning that emulator success is not hardware proof [ANEC] ([LESSONS_LEARNED ch. 5, 8](https://raw.githubusercontent.com/4kbyter/ps2docs/main/LESSONS_LEARNED.md)).
- The EE FPU is single precision, non-IEEE (no NaN/Inf/denormals), so compiler constant folding can differ from hardware ([PS2Build](https://ps2build.dev/guide/optimization)). [DOC]
- PS2Build reports `-O3` can be much slower than `-O2` and PGO is unavailable ([PS2Build](https://ps2build.dev/guide/optimization)).

## Contradictions and gaps

The notes could not establish the following; none is filled from memory.

- **SyncDCache cost model.** The DMA notes assumed a ranged writeback; the EE notes read the ps2sdk source and found an all-lines index walk. The EE finding wins (it is source-based), but actual cycle costs of both and of `FlushCache(0)` (closed kernel) are unmeasured.
- **Does "VU finished" include an in-flight XGKICK?** Not stated anywhere read; ps2tek's FLUSH/MSCALF versus FLUSHE/MSCAL split implies not, as inference only. This blocks a safe verdict on entry 11.
- **ER0 trigger conditions.** ps2tek says only "DMAtag mismatch"; the hypothesis about tags ending mid-command is unverified. No hardware report on VIF1_ERR with TTE chains was found.
- **TOPS update rule, XTOP/XITOP semantics, buffer-size recipes.** Not found; Sony's VU and VIF manuals were not reachable.
- **Hardware costs never found:** frame/Z/texture page-miss cycles; trilinear versus bilinear fill factor; CLUT reload cost; TEXFLUSH cost (only an anecdote); texture cache size; GIF/DMA tag overhead in cycles; minimum batch size to amortise a GIF tag; Z-clear time at 512x448 CT16; EE FPU divide/sqrt latency; soft-double cost; MPG upload cost; cost of ADC-suppressed vertices; PAL/NTSC spin-wait versus semaphore cost.
- **Whether CT16 pages halve page breaks versus CT32** for wide triangles: unmeasured.
- **Write-allocate behaviour of the R5900 D-cache, UCAB write-combine size and cost, whether PREF is functional:** not confirmed.
- **VU1 cycles per vertex.** No published figure below about 15 cycles; ps2gl and Tyra VU source, and the Sony VU manual, were not read. The CLIPW-to-FCAND spacing was not confirmed from a primary source.
- **VIF UNPACK V4-8 and V4-5 bit layouts** were not extracted; the PS2Optimisations PDF was only partly text-recoverable (several slides are diagrams or plots without values).
- **Naughty Dog relocation and offline vis generation:** not documented in OpenGOAL pages; vis strings are "not loaded" in the port. The van Waveren PVS-compression paper body was unreadable. Nothing citable on Renderware, Criterion, Gran Turismo or Black visibility.
- **Near-plane clipping with attribute interpolation on VU1:** no PS2 source read (ps2gl and Tyra clip code unread). OpenGOAL's belief that its near renderer does scissoring is the author's opinion.
- **COP2 context save across interrupts and the VU0 stall rules (VBSY, VWAITQ):** no accessible source.
- **Official Sony GS CSR/SMODE2/DISPFB bit text and field/frame flip behaviour:** secondary sources only. The 3-field display on a missed deadline is the user's observation plus reasoning. BUSCLK 147.456 MHz was not verified in the notes.
- **Does the current renderer already do X?** For entries 2, 3, 4, 7, 8, 9, 10, 15, 16 the notes did not read CoD4PS2 source; "already used" fields marked unknown must be checked against the code before work starts.
- **Source quality caveat:** LESSONS_LEARNED is a self-reported single-project handbook; JBIT states it was not measured on hardware. Both are tagged [ANEC] or theory.

## Evidence type by claim group

| Claim group | Evidence type | Source |
|---|---|---|
| Cache sizes, LRF, miss cost | documented | ps2tek COP0 caches |
| SyncDCache scan, DHWBIN | documented (SDK source) | ps2sdk kernel.S |
| VIF flush/MSCAL semantics, MARK, UNPACK | documented | ps2tek |
| FMAC/DIV/XGKICK timing | documented | ps2tek |
| GS peak rates, TEXFLUSH, CLD, ZTE rule, erratum | documented | GS User's Manual |
| 30-40% aligned REF gain, strips of 32 px, mip in one page | vendor slide | SCEE 2002 |
| Upload MB/s by format | vendor slide (measured by Sony) | SCEE 2002 |
| TIE+IRQ ends transfer, ER0 not implemented | emulator source | PCSX2 Vif1_Dma.cpp, Vif.cpp |
| 206 TEXFLUSH about 2.1 ms; packed mip pyramid; front-to-back flat | third-party hardware anecdote | LESSONS_LEARNED |
| 3.7x-7x cache aliasing, -O3 3x slower | third-party benchmark, PCSX2 cannot reproduce | PS2Build guide |
| Page-fill arithmetic, VRAM page budgets, PAL/NTSC budgets | inference | derived from cited figures |
| Entries 5, 8, 9, 11, 12, 13, 14, 17 benefit estimates | inference | none measured |
| Clip/no-clip classification, ID-buffer validation | inference (own proposals) | none |

## Conclusion

The notes point at a counter-intuitive ordering: the cheapest and most verifiable work is outside the VU1 microcode. Timestamp every frame from the GS FINISH event, count GS state writes per frame, and fix state churn and chain alignment first, because those have an anecdotal hardware precedent (about 2 ms) and almost no visual or corruption risk. Microcode pipelining, flush removal and chain-region fences have larger theoretical upside but carry hardware-only failure modes that PCSX2 cannot reveal, so they should wait for hardware access and a stress-comparison harness.

The biggest unknown is not a technique but a measurement: no source in the notes tells whether a CoD4PS2 frame on a Slim is limited by the GS, the VU1 or the EE. Until FINISH timestamps answer that on real hardware, every expected-benefit figure here is a ranking aid, not a prediction.
