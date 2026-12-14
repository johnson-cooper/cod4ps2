# Benchmark record, 2026-12-13

## Console results

No retail PS2 runs in this record. PAL and NTSC console performance and USB and MMCE behavior remain unverified. Keep the default packet layout while awaiting console data.

## Builds and inputs

Starting revision `8c9be89`, 0.0.13. PS2Build v2026.11.11, EE GCC 15.3.1 20260823, GNU99, -O2, -fno-math-errno. The desktop converter reports 0.0.0 from workspace metadata. Use the 0.0.13-era local packs together, C4PK 1, CLP 1, RMS 6, visibility 1. No reconversion. The exact historical converter executable that made the staged data is unknown. Local hashes are in `build/perf-8c9be89/pack.csv`.

| File under build/shots/bench-8c9be89 | SHA-256 prefix | Role |
|---|---|---|
| stock.elf | 303DAF5FF941 | Uninstrumented development build, archived before edits |
| A.elf | E1B60FC979B3 | Instrumented baseline with original renderer |
| B.elf | DB1B2D1199A4 | A plus sort and scratch changes, baseline for D |
| C.elf | BC5C33754252 | B plus compact tags |

The earlier B release (59100AAA65FD) is archived in build/perf-8c9be89/clip/release-before.elf. The subsequent Epace release (337F4F563F21) is preserved under build/perf-8c9be89/guard/before. See [current release](#recovered-bursts-and-renderer-replay). It ignores development controls. The original pre-existing ELF and its neighboring data were preserved separately in `build/perf-8c9be89`. The A/B/C builds use identical instrumentation, so comparisons don't include the cost of adding probes to a release build.

## Repeat on hardware

1. Put A.elf and B.elf beside the same writable `cod4ps2` folder in a separate test directory. Use a clean default profile with PIPE 2, bilinear on, balanced players, auto detail, triangle cap on, sliders 5/5/3, full hidden checks and overlay off. Keep the server and autojoin files out of offline tests. Use native video, 512×448 interlaced CT16 + Z16. Record SCPH model, PAL/NTSC, boot device, ELF hash and pack hashes.
2. Write one map name to `cod4ps2/map.txt` and one pose to `cod4ps2/view.txt` in ASCII. Offline horizontal FOV is 65°. For Backlot use `mp_backlot` with `-104 -2214 234 94 0`, Bloc `mp_bloc` with `1744 -5824 188 180 0`, Crossfire `mp_crossfire` with `4042 -46 70 285 0`, Shipment `mp_shipment` with `652 -556 404 130 0`. Also repeat Pipeline `mp_pipeline` at `301 -60 204 90 0`.
3. Set `cod4ps2/bench.txt` to `fixed 16 60` to reproduce the sweep. For longer runs use `fixed 120 1200` on both builds. One pose per boot. Archive any prior `bench.out` and `shot00.tga` before each run. After the window, collect the summary first and the screenshot second. Readback may stop further rendering. Store captures under ignored `build/shots`. If writing the summary fails to open, it goes to stdout. Confirm map, program and frame count.
4. Alternate A/B/B/A with at least three observations per build. Repeat B/C separately. Compare unpadded work, sort, chain, waits, means, P95/P99, missed fields, tag high water, arena failures and RGB. Reject fallback, faults, missing frames, drift in geometry or image mismatches. Use TIMING and NO PIXELS in separate boots without bench.txt to inspect fill sensitivity. Those overlays freeze the frame-time controller.
5. Use `adaptive 120 1200` with a pose to leave the controller active. For multiplayer use `live 120 1200` without view.txt, join normally with overlay off, and keep the same server, players and settings. Capture starts on the first valid living frame. Repeat with movement, occlusion, effects, deaths and rotation. An invalid world, dropped connection, overlay or VU1 fault aborts the active window. Remove bench.txt after testing.

## What the numbers mean

The development build retains up to 1,200 unsigned COP0 Count deltas (4,800 bytes) plus bounded aggregates. G builds also allocate a [timing trace](MEMORY_BUDGET.md#capture-storage-and-pacing-2026-12-13). One frame must be shorter than a Count wrap, about 14.56 s. At least one warm-up flip seeds the interval. Samples run from one gsKit flip return to the next. Work runs from frame start through final queue submission, excluding the vsync section. It includes stalls and overlapped work. Small post-flip bookkeeping gaps remain. The start and end timestamps may wrap multiple times over the whole capture.

Field bins round to nearest native interval. Missed counts frames taking at least three fields, streak is their longest run. P50, P95 and P99 use nearest rank. Low FPS inverts the average of the slowest rounded-up 1% or 0.1%. Both reduce to the worst frame at 60 samples. These short runs identify regressions, with limited tail resolution. No GS FINISH wait was added. Neither queue return nor GIF idle provides a raster completion timestamp. [gsKit sync_flip](https://github.com/ps2dev/gsKit/blob/master/ee/gs/src/gsCore.c) waits for sync and programs the display buffer after the first frame.

Receive includes packet processing. Predict includes collision. Sim covers offline ticks. Sort is nested in cull. Chain covers world packet additions, props have their own interval. Trace overlaps world during in_wait. The DMA, VIF/VU and GIF poll stages exclude useful callbacks and partition observed busy time. They are not utilization percentages. Payload counts REF qwords including programs, constants, GS state and padded vertex streams. Tags are separate. Runs count MSCAL. States count DIRECT packets. Peak tags and blocks measure occupied array slots including ranges still in flight. Arena peaks and failures are cumulative since boot. The RAM-above-image value excludes the loaded image but includes stacks and SDK demands.

## PCSX2 fixed-camera sweep

PCSX2 d75a0ad, EECycleRate 0, EECycleSkip 0, NTSC, clean defaults as above. One fresh boot per map and variant. First spawn, eye raised 60 map units, yaw from that spawn, pitch zero. No players. The frame-time controller was held, while normal layer selection and fades still ran. Each row covers 16 warm-up frames and 60 measured flips per build. One post-window RGB frame was checked per run.

The 20 equally weighted pose means for work were **17.046 / 16.943 / 16.888 ms** for A/B/C. Distance sort averaged 0.725 / 0.637 / 0.637 ms. Average flip interval stayed at 25.873 ms across the sample. C reduced tags by 16.1% against B, with higher work on Backlot and Pipeline. Pipeline used exactly 16,000 slots in C. No VU1 stop, reported allocation failure or RGB difference in the sweep. All three builds submitted matching mean vertices, runs and triangles per pose. This tests one endpoint per map, with no sustained FPS or full visibility claim.

The common presentation columns apply to all three builds. Missed two-field deadlines were zero on each. Work is in ms. Tags, runs and vertices are per-frame averages rounded for display. Permanent and map peaks show B in KiB. See the local `build/perf-8c9be89/abc.csv` for every measured field, exact poses, ELF hashes, wait intervals, A/B/C memory and pixel counts.

| Map | Mean | P95 | P99 | Low 1% | Work A/B/C | Tags A/B/C | Runs | Vertices | Perm/map KiB |
|---|---:|---:|---:|---:|---|---|---:|---:|---|
| mp_backlot | 33.367 | 33.367 | 33.367 | 29.970 | 26.313 / 26.088 / 26.166 | 25863 / 25863 / 21596 | 4265 | 143472 | 3388.6 / 15520.0 |
| mp_bloc | 33.367 | 33.367 | 33.367 | 29.970 | 25.965 / 25.803 / 25.688 | 18308 / 18308 / 15389 | 2919 | 100572 | 3431.7 / 16120.9 |
| mp_bog | 16.683 | 16.683 | 16.683 | 59.940 | 7.323 / 7.311 / 7.300 | 2782 / 2782 / 2326 | 457 | 20581 | 3279.1 / 6324.5 |
| mp_broadcast | 33.367 | 33.367 | 33.367 | 29.970 | 19.872 / 19.754 / 19.732 | 21081 / 21081 / 17587 | 3489 | 119037 | 3402.3 / 11568.8 |
| mp_carentan | 33.367 | 33.367 | 33.367 | 29.970 | 21.202 / 21.050 / 20.977 | 14421 / 14421 / 12265 | 2156 | 61972 | 3462.0 / 18239.0 |
| mp_cargoship | 33.367 | 33.367 | 33.367 | 29.970 | 21.470 / 21.346 / 21.231 | 24665 / 24665 / 20663 | 4004 | 125587 | 3332.3 / 11571.9 |
| mp_citystreets | 33.367 | 33.367 | 33.367 | 29.970 | 23.332 / 23.127 / 22.744 | 18441 / 18441 / 15613 | 2828 | 84947 | 3426.6 / 17095.3 |
| mp_convoy | 33.367 | 33.367 | 33.367 | 29.970 | 19.662 / 19.503 / 19.434 | 14324 / 14324 / 12114 | 2210 | 73296 | 3401.8 / 18265.7 |
| mp_countdown | 33.367 | 33.367 | 33.367 | 29.970 | 18.039 / 17.945 / 17.877 | 15848 / 15848 / 13189 | 2659 | 102308 | 3359.4 / 17191.2 |
| mp_crash | 16.961 | 16.683 | 33.367 | 29.970 | 16.358 / 16.254 / 16.207 | 9789 / 9789 / 8285 | 1504 | 54188 | 3346.7 / 10033.3 |
| mp_creek | 16.683 | 16.683 | 16.683 | 59.940 | 12.151 / 12.105 / 12.084 | 4584 / 4584 / 3814 | 770 | 34803 | 3356.0 / 14729.1 |
| mp_crossfire | 16.683 | 16.683 | 16.683 | 59.940 | 13.443 / 13.356 / 13.302 | 12082 / 12082 / 10197 | 1885 | 63599 | 3405.2 / 15247.9 |
| mp_farm | 16.683 | 16.683 | 16.683 | 59.940 | 7.656 / 7.609 / 7.590 | 4891 / 4891 / 4091 | 800 | 33612 | 3357.2 / 13784.3 |
| mp_killhouse | 33.367 | 33.367 | 33.367 | 29.970 | 19.333 / 19.302 / 19.271 | 6780 / 6780 / 5639 | 1141 | 47257 | 3271.9 / 6875.2 |
| mp_overgrown | 16.683 | 16.683 | 16.683 | 59.940 | 10.129 / 10.084 / 10.063 | 4684 / 4684 / 3906 | 778 | 34338 | 3390.5 / 17262.1 |
| mp_pipeline | 33.367 | 33.367 | 33.367 | 29.970 | 24.900 / 24.749 / 24.810 | 24154 / 24154 / 20197 | 3957 | 135140 | 3385.6 / 16119.5 |
| mp_shipment | 16.683 | 16.683 | 16.683 | 59.940 | 6.874 / 6.839 / 6.817 | 5008 / 5008 / 4224 | 785 | 27921 | 3266.2 / 3246.7 |
| mp_showdown | 16.683 | 16.683 | 16.683 | 59.940 | 9.791 / 9.763 / 9.740 | 5380 / 5380 / 4468 | 912 | 35390 | 3474.4 / 10844.5 |
| mp_strike | 33.367 | 33.367 | 33.367 | 29.970 | 23.103 / 22.947 / 22.869 | 16476 / 16476 / 13963 | 2513 | 76044 | 3432.8 / 18156.3 |
| mp_vacant | 16.683 | 16.683 | 16.683 | 59.940 | 14.001 / 13.924 / 13.865 | 14504 / 14504 / 12037 | 2467 | 85039 | 3297.0 / 7466.7 |

## Additional PCSX2 checks

The release build reached frame 600 in the default offline Shipment boot with VU1 ready. An adaptive Bloc check at `1744 -5824 188 180 85` used 30 warm-up and 120 measured flips per build. A/B/C work was 8.887 / 8.881 / 8.872 ms, including 7.060 / 7.060 / 7.058 ms in clipping. All averaged 16.683 ms between flips, with identical endpoint RGB and 18,912 vertices each. This floor pose merits an EE clipping study. See `build/perf-8c9be89/floor.csv`.

## PCSX2 live checks

B, local cod4e development server, Shipment, NTSC, default profile and auto class, 120 warm-up frames. No controlled player inputs. These are independent smoke tests with differing spawn views, deaths and server activity. The development server warned about an unavailable fire effect. No CoD4x authentication setting was changed. No retail comparison.

| Configured bots | Frames | Mean / P95 / P99 ms | Low 1% / 0.1% FPS | One / two fields | Misses | Work ms | Receive / predict / players ms |
|---|---:|---|---|---|---:|---:|---|
| 2 | 600 | 23.663 / 33.367 / 33.367 | 29.970 / 29.970 | 349 / 251 | 0 | 6.982 | 0.371 / 0.141 / 0.003 |
| 8 | 1200 | 16.725 / 16.683 / 16.683 | 47.914 / 29.970 | 1197 / 3 | 0 | 6.899 | 0.474 / 0.336 / 0.288 |

The 8-bot run spent 0.193 ms per frame in body transforms and 0.025 ms in traces, with 0.004 ms of callback work during waits. Both runs reported zero arena allocation failures. The 2-bot run had negligible player drawing. The difference between runs cannot establish a player-count scaling curve. Peak map use was 3,324,660 bytes, frame scratch 98,304 bytes and GS allocation 3,622,912 bytes. Per-run summaries are in the local live and crowd subdirectories. Snapshot decode alone, filesystem and audio cost, exact GS finish, hardware stall counts, prolonged play, action-by-action regression and map rotation remain unmeasured.

## EE clipping and presentation follow-up

The development ELFs under build/shots/bench-8c9be89 use the same local packs and PIPE 2. The default build keeps compact tags disabled. No converter change or asset regeneration is needed. Test on the same device with the settings in **Repeat on hardware** above.

| Build | SHA-256 prefix | Purpose |
|---|---|---|
| Dbase | 667A9BBCA58E | B with after-window reporting of existing clipping counters |
| Dflags | 24C7AF925EB1 | Dense flag reset, reuse per-corner masks |
| Dxyz | 794B993B4B1C | Also store XYZ only and reset map-specific cluster metadata |
| Dpoly | 7BF8785BB4CD | Also carry plane distance and alternate polygon buffers |
| Dfinal | EA2947675F42 | Also simplify the basis and skip unused VU0 column packing |
| TurnBase | 99EC83C0D7B2 | Pre-D scene with the turn harness and map reset |
| TurnD | EDD357D9ED2D | Dfinal with the turn harness |
| Epace | 2E89D26585F6 | TurnD with interval-based hold entry and field-relative recovery |

**Hardware comparison kit** in build/perf-8c9be89/clip/hardware contains TurnBase, TurnD and Epace plus SHA256SUMS.txt and six sets of plain-text controls under presets. Place the selected controls in a fresh test copy of cod4ps2 beside the ELFs. Keep the live run free of view.txt and map.txt. Use TurnBase vs TurnD to isolate EE work, then TurnD vs Epace for pacing. Alternate the order. The same builds support fixed, adaptive, turn and live. Select the experiment by ELF. Leave optional VU0 clipping off. Record the overlay separately, especially work, transform, triangle, chain, DMA wait, VU1 work and any hold messages. Report frame histograms with P95/P99, peak memory and any fallback. The compact tag variant C is independent.

| Map | Eye X Y Z yaw pitch | bench.txt | What to watch |
|---|---|---|---|
| mp_crash | 336 60 320 65 0 | fixed 120 600 | Unnecessary extra fields near a single-field deadline |
| mp_killhouse | 524 1040 300 90 0 | turn 24 120 | Near-plane crossings, seams and depth |
| mp_bloc | 1744 -5824 188 180 85 | adaptive 30 120 | Ground at a steep angle |
| mp_bloc | 1744 -5824 188 180 0 | turn 24 120 | Mixed VU1 and EE geometry |
| mp_backlot | -104 -2214 234 94 0 | turn 24 120 | Work during steep pitches and changes of heading |
| mp_shipment | Omit view.txt | live 120 1200 | Crowded match with default detail controller |

The turn camera makes two revolutions in the measurement window, with one sinusoidal pitch cycle of amplitude 80° clamped to ±85°. Position stays fixed. Its frame index determines angles. Warm-up and the post-window capture use the start pose. The controller for detail stays frozen. A 32-bit rolling hash covers each measured frame's VU1 vertex, run and triangle counts and the three EE clip counts. A match is evidence about workload, with possible hash collisions. Only the settled endpoint has an RGB capture. Run scripts/bench_maps.ps1 with -Mode turn -Warmup 24 -Frames 120 using the three turn maps. The comparator rejects missing or mismatched turn hashes. Older fixed records leave newer columns blank.

### Isolated EE measurements in PCSX2

| Work ms | Dbase | Dflags | Dxyz | Dpoly | Dfinal |
|---|---:|---:|---:|---:|---:|
| Killhouse | 19.302 | 18.219 | 18.229 | 17.472 | 17.416 |
| Shipment | 6.839 | 6.786 | 6.788 | 6.626 | 6.609 |
| Bloc | 25.803 | 25.504 | 25.544 | 25.484 | 25.500 |

All six Dflags test poses reduced work, with exact endpoint RGB. Dxyz saved permanent RAM but cost up to 0.040 ms on the six fixed views. The polygon loop saved 0.757 ms on Killhouse. The last setup change gained 0.056 ms there but cost 0.016 ms on Bloc. Small timing differences may depend on code placement. On the adaptive Bloc floor pose Dbase to Dfinal reduced work from 8.881 to 8.625 ms and clipping from 7.059 to 6.806 ms. Both transformed 10,506 vertices, flagged 8,012 as outside the VU1 margin, passed 13 triangles to subsequent checks and matched RGB. A candidate can still be culled or degenerate. Dfinal spent 5.011 ms on vertex work and 1.795 ms on triangles. See [implementation](VU1_OPTIMIZATION.md).

### Presentation control

Across the 20 fixed poses Dfinal lowered mean work to 16.536 ms from B's 16.943 ms. Mean flip interval increased from 25.873 to 26.096 ms. Crash alone changed field counts. It went from 59 one-field and one two-field interval to 43 and 17 despite lower work. The previous hold was triggered by work above 15 ms. The extra wait in gfx_end_frame is conditional on finishing before 31/32 of the field. Faster completion can therefore trigger additional waits under the same hold.

Epace counts flip intervals reaching 1.5 native fields. Six such intervals within a 60-interval window request the two-field hold starting on the next frame. Recovery requires 120 consecutive frames of unpadded work below two thirds of a native field. This replaces a fixed 11 ms recovery test. The first flip seeds the counter. This changes presentation only. No detail thresholds, player tests, packet schedules or simulation rates were retuned.

### Final fixed views in PCSX2

NTSC, fixed 16 60, same settings and poses as A/B/C. Each time is in milliseconds. At each Epace pose all 60 flips occupied the same number of fields, so mean, P50, P95, P99 and worst coincide at the displayed precision. Both low metrics are 59.940 FPS at 16.683 ms and 29.970 FPS at 33.367 ms. Nine poses presented every field and eleven every two fields. Crash had 60 one-field flips in Epace. No other pose changed field counts from B. Across all views there were zero three-field or longer flips. Measured sample count was 1,200 per build.

| Map | Work B / Epace | Clipping B / Epace | Epace flip | Permanent bytes saved |
|---|---:|---:|---:|---:|
| mp_backlot | 26.088 / 25.800 | 2.352 / 2.066 | 33.367 | 16,416 |
| mp_bloc | 25.803 / 25.503 | 7.008 / 6.712 | 33.367 | 20,752 |
| mp_bog | 7.311 / 6.394 | 4.705 / 3.791 | 16.683 | 6,608 |
| mp_broadcast | 19.754 / 19.593 | 2.165 / 2.008 | 33.367 | 37,120 |
| mp_carentan | 21.050 / 20.793 | 3.442 / 3.187 | 33.367 | 21,872 |
| mp_cargoship | 21.346 / 21.164 | 0.922 / 0.742 | 33.367 | 17,056 |
| mp_citystreets | 23.127 / 22.962 | 2.174 / 2.010 | 33.367 | 8,720 |
| mp_convoy | 19.503 / 19.365 | 1.070 / 0.934 | 33.367 | 9,888 |
| mp_countdown | 17.945 / 17.415 | 3.591 / 3.062 | 33.367 | 17,424 |
| mp_crash | 16.254 / 15.495 | 4.655 / 3.901 | 16.683 | 13,456 |
| mp_creek | 12.105 / 11.980 | 7.001 / 6.879 | 16.683 | 14,784 |
| mp_crossfire | 13.356 / 13.146 | 1.971 / 1.770 | 16.683 | 10,832 |
| mp_farm | 7.609 / 7.305 | 2.026 / 1.720 | 16.683 | 22,480 |
| mp_killhouse | 19.302 / 17.408 | 13.532 / 11.643 | 33.367 | 17,424 |
| mp_overgrown | 10.084 / 9.547 | 4.643 / 4.112 | 16.683 | 16,576 |
| mp_pipeline | 24.749 / 24.647 | 3.654 / 3.554 | 33.367 | 20,720 |
| mp_shipment | 6.839 / 6.607 | 2.196 / 1.965 | 16.683 | 17,392 |
| mp_showdown | 9.763 / 9.231 | 4.507 / 3.977 | 16.683 | 78,160 |
| mp_strike | 22.947 / 22.680 | 4.563 / 4.299 | 33.367 | 9,808 |
| mp_vacant | 13.924 / 13.714 | 2.779 / 2.570 | 16.683 | 10,736 |

Mean pose work fell from 16.943 to 16.537 ms (2.4%), including clipping from 3.948 to 3.545 ms (10.2%). Mean flip duration moved from 25.873 to 25.859 ms. Mean chain construction was 7.619 / 7.620 ms and measured DMA wait 0.514 / 0.513 ms. Every pose matched B for endpoint RGB, submitted VU1 runs, triangles and vertices, tags, payload quadwords, peak slots, GS allocation and map arena use. No arena failures or VU1 stops were reported. See the A/B/C table for unchanged geometry counts. Development summaries and per-pose ELF hashes are retained locally in build/perf-8c9be89/clip/B-Epace.csv. These are short emulated samples. They do not measure GS completion or establish stable hardware frame rates.

### NTSC motion in PCSX2

TurnBase / TurnD / Epace in that order, turn 24 120. Each row matched for ordered workload fingerprint and settled endpoint RGB. All nine runs had P95, P99 and worst intervals of 33.367 ms with zero three-field misses. The Killhouse turn in Epace still spent one extra field across 120 frames compared with TurnBase, despite less work. Bloc had the same interval counts and Backlot saved five fields. The capture does not isolate GS completion or the cause of each individual long frame.

| Map | Mean work ms | Mean clip ms | Mean flip ms | One-field flips | Fingerprint |
|---|---|---|---|---|---|
| Killhouse | 13.234 / 11.831 / 11.829 | 9.674 / 8.274 / 8.272 | 28.362 / 28.779 / 28.501 | 36 / 33 / 35 | 557bf620 |
| Bloc | 16.131 / 15.821 / 15.822 | 7.821 / 7.517 / 7.516 | 29.474 / 29.752 / 29.474 | 28 / 26 / 28 | 18260047 |
| Backlot | 11.462 / 11.248 / 11.255 | 3.037 / 2.832 / 2.835 | 29.613 / 29.335 / 28.918 | 27 / 29 / 32 | d0bd257d |

### Longer NTSC and forced PAL checks in PCSX2

The 600-frame NTSC Crash comparison isolated pacing using TurnD and Epace, with 120 warm-up frames. Both averaged 15.483 ms work and 3.902 ms clipping. All 600 TurnD intervals took two fields, mean and P99 33.367 ms. All 600 Epace intervals took one field, mean and P99 16.683 ms, worst 16.689 ms. Both had zero three-field misses and identical endpoint RGB. The longer warm-up allows the prior hold to engage before sampling.

Two temporary development builds under build/perf-8c9be89/clip/pal selected GS_MODE_PAL instead of detecting the ROM. PalBase (CB8F190E97A4) used the pre-D scene and original hold with the turn harness. PalE (88B535146624) used Epace logic. The checked-in gfx_init still detects native mode. These are forced PAL emulator checks at 512×448, fixed 24 120. Each row matched RGB and recorded zero three-field misses or arena failures.

| Map | Work before / after ms | Mean flip before / after ms | P95 and P99 before / after ms | One-field flips before / after |
|---|---|---|---|---|
| Crash | 16.248 / 15.485 | 34.167 / 20.000 | 40 / 20 | 35 / 120 |
| Killhouse | 19.308 / 17.406 | 33.333 / 20.000 | 40 / 20 | 40 / 120 |

### Final validation

The E release boot in PCSX2 reported the VU1 world path ready and reached frame 600 on the default offline scene. The release binary matches the saved release-E.elf by SHA-256. The build retained two warnings, an SDK nested comment and a possible existing HUD timer text truncation. All 14 desktop test programs and all 27 offline converter tests passed. The native tests include 32,768 ordered clipping comparisons and both field periods for pacing entry, hysteresis and counter wrap.

Epace joined a local development server configured with eight bots on Shipment. Using live 120 1200 and default auto class, 1,197 flips took one field and three took two. Mean was 16.725 ms, P95 and P99 16.683 ms, worst 33.367 ms. The 1% and 0.1% lows were 47.928 and 29.970 FPS. Mean work was 6.693 ms, including 1.549 ms of clipping, 0.475 ms receive, 0.338 ms prediction and 0.289 ms players. No three-field misses, VU1 stop or arena failures. The server again warned about an unavailable fire effect. This is an independent smoke test. No player input script, extended match, forced low-memory rotation or direct PC visual comparison was performed. The local run is under build/shots/bench-8c9be89/crowdD with Epace.elf.

## Prop clipping and view constants

The F16 release (SHA-256 prefix AD4D8EE69E01) is archived in build/perf-8c9be89/replay/before/cod4ps2.elf. The Epace release was preserved as build/perf-8c9be89/guard/before/cod4ps2.elf. The local hardware kit under build/perf-8c9be89/guard/hardware contains three development ELFs, checksums and preset text files. Use the same 0.0.13-era C4PK 1, CLP 1 and RMS 6 data as above. No reconversion. See [implementation](VU1_OPTIMIZATION.md#prop-clip-groups-and-view-constants-2026-12-13).

| Build | SHA-256 prefix | Purpose |
|---|---|---|
| Epace | 2E89D26585F6 | Previous default, fixed test reference |
| Fbase | 07D4AA38D786 | Epace with guard counters |
| Fview | 059B3E837A8E | Reuse world view constants and reduce paired plane comparisons |
| Fref | 4F34AA43A7DE | Fview with ordered clip candidate fingerprint |
| Fgroup | 28975612A5A9 | Trial with eight triangles per group for ordered world batches |
| Fprop | D0EAD37A9607 | Eight-triangle groups for both props and ordered world batches |
| F16 | FEAEE5F69EC7 | Selected build with 16-triangle groups for props only |

### Repeating the test

Use the hardware settings and alternating boot order described above. Check Epace vs F16 for the combined change, then Fref vs F16 to isolate the prop pass. Leave compact tags, optional VU0 clipping and the overlay off. Use timing and no-pixels overlays in separate boots. Record native mode, actual field counts, work, clip split, clip vertices, guard_saved, candidates, chain time, wait_dma and map high water. Archive the summary and TGA before each reboot. Presets specify map, eye position, yaw, pitch and duration.

| Map | Eye X Y Z yaw pitch | bench.txt |
|---|---|---|
| mp_killhouse | 524 1040 300 90 0 | fixed 120 600 |
| mp_bloc | 1744 -5824 188 180 85 | adaptive 30 120 |
| mp_killhouse | 524 1040 300 90 0 | turn 24 120 |
| mp_backlot | -104 -2214 234 94 0 | turn 24 120 |
| mp_bloc | 1744 -5824 188 180 0 | turn 24 120 |
| mp_countdown | -816 2080 444 290 0 | fixed 120 600 |
| mp_farm | 1632.1 4095.2 309.5 212 0 | fixed 120 600 |

guard_near and guard_side count world cluster classification attempts, near first. guard_unknown counts missing radii when a cluster table exists. guard_tris counts triangles in flagged bounded clusters. Retries can count twice. guard_saved counts triangles omitted from the EE list by the group test. VU1 still receives the original streams. For turns, draw_hash folds the batch, original triangle and plane mask of each partial candidate in order, then each frame number, VU vertex, run, triangle and EE candidate counts. The older turn_hash includes the transform count, which is expected to change.

Use scripts/compare_bench.py with --clip-pruning and the unpruned build first. This allows fewer transforms and checks VU1 workload, candidate count, RGB and, for turns, draw_hash. The normal mode continues to require matching transform workload on turns. Only use Fref and F16 for the new turn comparison. The digest checks identities and order with possible hash collisions. It cannot show differences in intermediate pixels.

### PCSX2 NTSC results

Same 20 packs, default PIPE 2 settings and first spawn poses as before, fixed 16 60. Times are milliseconds. Epace and F16 have different development counters. The isolated checks below help separate the changes. Per-map summaries and full ELF hashes are in build/perf-8c9be89/guard/Epace-F16.csv.

| Map | Work E / F | Clip E / F | EE vertices E / F | F one / two fields | Extra map bytes |
|---|---:|---:|---:|---:|---:|
| mp_backlot | 25.800 / 25.352 | 2.066 / 1.918 | 2,912 / 2,441 | 0 / 60 | 16,848 |
| mp_bloc | 25.503 / 21.820 | 6.712 / 3.312 | 10,636 / 3,352 | 0 / 60 | 19,890 |
| mp_bog | 6.394 / 6.416 | 3.791 / 3.826 | 3,441 / 3,168 | 60 / 0 | 17,034 |
| mp_broadcast | 19.593 / 18.538 | 2.008 / 1.166 | 2,581 / 1,197 | 0 / 60 | 18,230 |
| mp_carentan | 20.793 / 19.687 | 3.187 / 2.014 | 4,597 / 2,525 | 0 / 60 | 16,954 |
| mp_cargoship | 21.164 / 20.937 | 0.742 / 0.808 | 965 / 965 | 0 / 60 | 14,364 |
| mp_citystreets | 22.962 / 22.147 | 2.010 / 1.467 | 3,155 / 1,844 | 0 / 60 | 17,282 |
| mp_convoy | 19.365 / 19.154 | 0.934 / 0.990 | 1,371 / 1,371 | 0 / 60 | 8,448 |
| mp_countdown | 17.415 / 16.884 | 3.062 / 2.686 | 4,476 / 3,435 | 5 / 55 | 18,624 |
| mp_crash | 15.495 / 15.348 | 3.901 / 3.661 | 4,623 / 3,856 | 60 / 0 | 17,822 |
| mp_creek | 11.980 / 8.305 | 6.879 / 3.249 | 10,685 / 4,420 | 60 / 0 | 21,478 |
| mp_crossfire | 13.146 / 12.960 | 1.770 / 1.312 | 1,972 / 1,215 | 60 / 0 | 17,232 |
| mp_farm | 7.305 / 7.351 | 1.720 / 1.813 | 2,056 / 2,056 | 60 / 0 | 20,064 |
| mp_killhouse | 17.408 / 14.882 | 11.643 / 9.156 | 13,421 / 8,406 | 60 / 0 | 17,226 |
| mp_overgrown | 9.547 / 9.183 | 4.112 / 3.777 | 5,458 / 4,396 | 60 / 0 | 20,086 |
| mp_pipeline | 24.647 / 22.301 | 3.554 / 1.473 | 6,546 / 1,820 | 0 / 60 | 17,954 |
| mp_shipment | 6.607 / 5.852 | 1.965 / 1.258 | 2,214 / 659 | 60 / 0 | 15,876 |
| mp_showdown | 9.231 / 8.308 | 3.977 / 2.925 | 5,457 / 3,468 | 60 / 0 | 19,514 |
| mp_strike | 22.680 / 21.000 | 4.299 / 2.638 | 6,071 / 3,122 | 0 / 60 | 17,692 |
| mp_vacant | 13.714 / 12.786 | 2.570 / 1.195 | 3,419 / 1,131 | 60 / 0 | 16,498 |

Equal-weight mean work fell from 16.537 to 15.461 ms (6.5%). Clip time fell from 3.545 to 2.532 ms (28.6%). Mean partial transforms fell from 4,803 to 2,742 (42.9%). Mean chain time fell from 7.620 to 7.452 ms, while observed mean DMA wait rose from 0.513 to 0.614 ms. These phases can overlap. The mean flip interval fell from 25.859 to 24.955 ms. F16 presented 605 flips in one field and 595 in two. No three-field misses, reported arena failures or VU1 stops. Endpoint RGB, clip candidate counts, VU1 vertices, runs, triangles, payload, tags, cluster counts and GS allocation matched at every pose. Frame pacing and detail control were unchanged.

Every fixed F16 pose except Countdown had uniform field counts. P95, P99 and worst were 16.683 ms for one-field views and 33.367 ms for the rest, including Countdown. Countdown averaged 31.976 ms. Low 1% and 0.1% were 59.94 or 29.97 FPS respectively for those one-field or slower views.

* At fixed Bloc and Backlot Fbase to Fview reduced chain time by 0.268 and 0.281 ms. Epace to F16 reduced Bloc work by 3.683 ms and Creek by 3.675 ms.
* World grouping alone increased fixed Killhouse work from 17.357 to 17.828 ms. Including props dropped this to 15.013 ms. The selected prop-only build used 14.882 ms. On the steep adaptive Bloc view Fbase, Fgroup, Fprop and F16 work was 8.627, 8.753, 4.623 and 4.695 ms. F16 transformed 3,355 vertices instead of 10,506 and still saw 13 candidates. All four endpoints matched. On Bloc, the final prop table used 19,884 bytes compared with 77,748 for both eight-triangle tables.
* F16 increased work against Epace by 0.022 ms on Bog and 0.046 ms on Farm. Compared to Fref with the same instrumentation the costs were 0.021 and 0.088 ms. Farm skipped zero triangles in this pose. Both stayed at one field per frame.
* On Killhouse with 120 warm-up and 600 measured frames, Epace to F16 reduced work from 17.404 to 14.860 ms and clipping from 11.649 to 9.155 ms. All 600 intervals changed from two fields to one. P95, P99 and worst went from 33.367 to 16.683 ms. Both low rates went from 29.97 to 59.94 FPS. The endpoints matched. This is one empty scene in PCSX2.

### Build and fallback checks

PS2Build v2026.11.11 built the release, which reached frame 600 with VU1 ready in the default PCSX2 boot. All 14 native programs and 27 offline converter tests passed. The release retains the SDK nested-comment and HUD timer format warnings. The converter build retains an unused helper warning. No VSM source changed.

The native frame test checks generated quantized groups against scalar corner tests. Among 32,768 trials 15,441 groups were skipped, 6,826 contained candidates, and none of those were missed. An additional local MSVC probe of the list and allocator functions checked insufficient space, small batches, retained world offsets, ordered results, a partial tail, an overflowing 65,535-triangle batch and an empty result. An actual map rotation at the allocation limit remains untested.

PalF (5A28E183B48E) is a temporary development build with forced GS_MODE_PAL. Against PalE in fixed 24 120, Crash work went from 15.485 to 15.338 ms and Killhouse from 17.406 to 14.870 ms. Both poses held 20.000 ms between flips, matching RGB and candidate counts. The release retains native mode detection.

### Motion checks

Fref vs F16, turn 24 120. All three endpoint images and ordered candidate fingerprints matched across builds. All runs stayed within two fields. Backlot still took two more fields over its 120-frame turn despite needing less work.

| Map | Work ms | Mean flip ms | One-field flips | P99 ms | draw_hash |
|---|---|---|---|---|---|
| Killhouse | 11.842 / 11.055 | 28.501 / 16.683 | 35 / 120 | 33.367 / 16.683 | c2404407 |
| Bloc | 15.722 / 12.303 | 29.335 / 29.057 | 29 / 31 | 33.367 / 33.367 | 47d72f33 |
| Backlot | 11.154 / 10.235 | 28.918 / 29.196 | 32 / 30 | 33.367 / 33.367 | a4452e23 |

### Shipment multiplayer checks

Local cod4e development server with eight configured bots, default auto class, no input script, NTSC live 120 1200. The prior Epace run and the first F16 run are included alongside a fresh sequential Epace/F16 pair. Each completed without a three-field miss, arena allocation failure or reported VU1 stop. The server still warned about an unavailable fire effect.

| Capture folder | Build | Mean flip / P99 ms | One / two fields | Work ms | Clip ms | Player draw ms | Mean submitted triangles |
|---|---|---|---|---:|---:|---:|---:|
| crowdD | Epace | 16.725 / 16.683 | 1197 / 3 | 6.693 | 1.549 | 0.289 | 7838 |
| crowdF | F16 | 19.422 / 33.367 | 1003 / 197 | 7.016 | 1.484 | 0.360 | 8363 |
| check-Epace | Epace | 16.683 / 16.683 | 1200 / 0 | 6.001 | 2.012 | 0.040 | 6559 |
| check-F16 | F16 | 19.881 / 33.367 | 970 / 230 | 6.902 | 1.525 | 0.408 | 8171 |

Both F16 sessions had worse presentation timing. These independent joins did not control spawn, visibility or client activity. The repeated F16 run submitted about 25% more triangles and spent 0.408 ms drawing players versus 0.040 ms for Epace. A live pacing regression remains possible. Replay the same camera, snapshots and input timeline with hold transitions recorded before considering these runs a controlled comparison. The earlier release is preserved locally. No console performance or PC parity conclusion follows.

## Recovered bursts and renderer replay

Gfinal release build/bin/cod4ps2.elf (SHA-256 prefix DE45B549E540). PCSX2 only. PS2Build v2026.11.11, same local packs and settings as above. The release build retains native video selection. No reconversion, profile migration or VU program change. The local hardware kit in build/perf-8c9be89/replay/hardware contains the development builds, archived releases and checksums. Use a development ELF for measurements.

| Development ELF | SHA-256 prefix | Renderer | Pacing |
|---|---|---|---|
| Gprev | 27517106E27E | Earlier Epace path with current probes | Prior interval rule |
| Gtrace | 1805D2A368AC | F16 | Prior interval rule |
| Gpace | B800EFA13C1B | F16 | Trial with clean-tail check at the boundary only |
| Gconfirm | 5DBDBBE42EE4 | F16 | Final rule, isolated turn tests |
| Gfinal | C56EE55F4B73 | F16 | Final rule, rebuilt from workspace |

The Gconfirm and Gfinal source trees and configs matched byte for byte. The two 982,416-byte ELFs differed in two digits of the embedded build time only.

### What changed

In src/platform/frame_pace.h, frame_pace_update still evaluates 60 unheld flips and requires six intervals of at least 1.5 native fields. Gpace skipped entry after 15 clean flips but still held if a burst ended shortly before the boundary. Gfinal enters immediately if the window ends late. After 1 to 14 on-time flips it waits for another miss. Once the streak reaches 15, even across the boundary, the pending decision expires. Frames spent waiting for confirmation still count in the next window. Fifteen consecutive on-time flips take about 250 ms NTSC or 300 ms PAL. This is a conservative guard chosen from the observed recovery, with no claim of optimality. The counter resets at the boundary, so no clean tail shortens the 120-frame recovery rule once held. The native frame test covers both periods, wraparound, all 55 possible clean tails after six consecutive misses, confirmation at every remaining offset, the recorded burst and recurring long frames. No change to scene budgets, simulation or visual settings.

In development builds, gfx_end_frame counts actual extra sync calls via PERF_EXTRA_SYNC. main.c gives bench_flip the hold state on both sides of the update. A held frame that already took most of a field may need no extra wait. The 60-byte timing rows store the interval, unpadded work, logic, receive, predict, world, clip, visibility and player durations in EE cycles followed by held, next, extra wait, submitted triangles, player triangles tested and clip candidates. The timeline is buffered until the last measured flip. See [storage](MEMORY_BUDGET.md#capture-storage-and-pacing-2026-12-13).

The development bench_capture and bench_restore hooks in src/debug/bench.c and main.c save the camera, horizontal FOV, up to 16 poses and visibility history before the hidden-player pass. Record includes warm-up rows. The replay loader checks map, sizes, durations, CRC and parameter ranges. Map reset invalidates the recording. shot_after_flip captures the last replay view. Replay repeats visibility work and player drawing with fixed scene budgets. Network, prediction, first-person rendering, live HUD and effects are outside this comparison. Keep the same assets, profile and ABI. The stream is local test data, unsuitable for interchange between different layouts.

### Live captures

Local eight-bot server, Shipment, native NTSC, record 120 1200, default auto class, no scripted input. Each join has a different timeline. The first three runs used Gtrace. Runs four and five used Gpace. Run six used Gfinal. No three-field misses, arena failures or VU1 stops in these samples. The development server still reported an unavailable effect.

| Capture | CRC | Mean / P95 / P99 ms | Low 1% FPS | Work ms | One / two fields | Extra waits |
|---|---|---|---:|---:|---|---:|
| Gmatch1 | 321a56d4 | 16.683 / 16.683 / 16.683 | 59.911 | 6.184 | 1200 / 0 | 0 |
| Gmatch2 | b86f5f9d | 16.683 / 16.683 / 16.683 | 59.940 | 6.185 | 1200 / 0 | 0 |
| Gmatch3 | 91706d9a | 17.782 / 33.367 / 33.367 | 29.970 | 7.644 | 1121 / 79 | 62 |
| Gmatch4 | 675d580d | 16.725 / 16.683 / 16.683 | 47.950 | 8.211 | 1197 / 3 | 0 |
| Gmatch5 | 15cfea3b | 16.683 / 16.683 / 16.683 | 59.939 | 8.613 | 1200 / 0 | 0 |
| Gmatch6 | 2c7822dd | 16.711 / 16.683 / 16.683 | 51.377 | 8.929 | 1198 / 2 | 0 |

Gmatch3 had 17 unheld long flips averaging 19.067 ms work and 62 long flips with an extra wait averaging 13.089 ms work. The 60-frame window ending at frame 1138 contained 16 long flips followed by 28 clean flips. A local MSVC probe ran both versions of frame_pace_update on those same raw intervals through frame 1138. Only the earlier version requested a hold. The experiment ends at that decision. Removing a wait changes future timing, so the 62 waits cannot be counted as guaranteed savings. The earlier independent F16 and Epace runs did not record this information. Gmatch6 averaged 10,994 submitted triangles against 8,695 in Gmatch3. Its two isolated long flips never met the entry threshold. It validates a live run of the new build but cannot show the decision changing under identical network traffic.

### Identical renderer inputs

Offline replay 120 1200. Compared each recording with the replay frame by frame for submitted triangles, player triangles tested and clipping candidates. Compared offline pairs for byte-identical render.bin, ordered draw_hash, VU workload, DMA counts and exact endpoint RGB. No mismatch. All intervals were one field, mean and P95/P99 16.683 ms. Work and clip are measured in ms, clip is part of world.

| Capture | Build | Work | World | Clip | EE clip vertices | Player ms | Low 1% FPS | draw_hash |
|---|---|---:|---:|---:|---:|---:|---:|---|
| Gmatch1 | Gprev | 3.200 | 2.941 | 1.850 | 1593 | 0.086 | 59.933 | 73e243f5 |
| Gmatch1 | Gtrace | 3.059 | 2.799 | 1.712 | 1165 | 0.086 | 59.934 | 73e243f5 |
| Gmatch3 | Gprev | 4.527 | 3.613 | 1.930 | 1939 | 0.588 | 59.933 | 6138b7d2 |
| Gmatch3 | Gtrace | 4.230 | 3.316 | 1.642 | 1258 | 0.588 | 59.934 | 6138b7d2 |
| Gmatch3 | Gpace | 4.230 | 3.317 | 1.642 | 1258 | 0.588 | 59.934 | 6138b7d2 |
| Gmatch3 | Gfinal | 4.227 | 3.314 | 1.639 | 1258 | 0.588 | 59.934 | 6138b7d2 |

The F16 renderer reduced replay work by 4.4% and 6.6% against Gprev. The difference between Gtrace and Gfinal was just 0.003 ms. No replay requested an extra wait. Neither result establishes a live network speedup. The endpoint check covers a single image per offline run. PC visual parity remains unmeasured.

### Turning through heavy views

NTSC, PIPE 2, turn mode, 120 measured frames. Values show Gtrace then Gconfirm. Gpace matched Gconfirm with 24 warm-up frames and Gtrace with 48. That dependency on when the window closed motivated the confirmation step.

| Map | Warm-up | Mean flip ms | One-field flips | Extra waits | Work ms | P99 ms both | Low 1% FPS both |
|---|---:|---:|---:|---:|---:|---:|---:|
| Bloc | 24 | 29.057 / 20.993 | 31 / 89 | 58 / 0 | 12.302 / 12.283 | 33.367 | 29.970 |
| Backlot | 24 | 29.196 / 21.271 | 30 / 87 | 57 / 0 | 10.238 / 10.228 | 33.367 | 29.970 |
| Killhouse | 24 | 16.683 / 16.683 | 120 / 120 | 0 / 0 | 11.061 / 11.040 | 16.683 | 59.940 |
| Bloc | 48 | 32.394 / 20.993 | 7 / 89 | 82 / 0 | 12.302 / 12.286 | 33.367 | 29.970 |
| Backlot | 48 | 32.533 / 21.271 | 6 / 87 | 81 / 0 | 10.240 / 10.230 | 33.367 | 29.970 |

With 24 warm-up frames Gtrace entered a hold after measured frame 37. With 48 it entered after frame 13, just six clean flips after the first slow stretch on Bloc and five on Backlot. Gconfirm kept presenting on the first available field through both recoveries. The difference comes from sync time. On Backlot with 24 warm-up frames it fell from 18.951 to 11.036 ms, while the mean chain and measured DMA wait were unchanged at 4.382 and 0.278 ms. P95 and worst matched P99 in all five comparisons. No three-field misses. Motion still alternates between one and two fields. Neither build achieved a uniform single-field cadence throughout Bloc or Backlot.

All five comparisons matched turn_hash, draw_hash, per-frame triangle and candidate counts and endpoint RGB. Archives under build/perf-8c9be89/replay include all-turn.csv and all-shift.csv. Real controller response, latency and actual GS completion remain unmeasured.

### Fixed views and release checks

The PCSX2 NTSC 20-map sweep at fixed 16 60 compared F16 with Gfinal. All 20 endpoint RGB buffers, VU run, triangle, vertex and clipping counts, DMA tag and payload counts, VRAM, field histograms, mean intervals, P95 and P99 matched. Each build recorded 605 one-field and 595 two-field intervals, zero longer intervals, zero arena failures and a 24.955 ms equal-weight mean. Mean work was 15.461 / 15.455 ms. The small work delta includes differences in instrumentation. The new rule does not make steady heavy scenes cheaper. Ten fixed poses entered a hold but needed no extra sync calls. The per-map CSV in build/perf-8c9be89/replay/final-fixed.csv includes each pose, tails, low rates, queue statistics, timings and memory.

PalFinal (53EEA6CB9361) was a temporary development build forced to GS_MODE_PAL. Against PalF, fixed 24 120 on Crash and Killhouse held 20.000 ms for all 240 flips with matching RGB and no extra waits. Work went from 15.338 to 15.336 ms on Crash and from 14.870 to 14.864 ms on Killhouse. Neither is evidence of retail PAL performance.

The Gfinal release reached frame 900 with VU1 ready in the default PCSX2 boot. The 14 native executables, 27 offline converter tests and four Python trace tests passed. Run python -B tests/test_bench_trace.py for trace integrity checks. The release and development builds retained warnings for the SDK comment and HUD timer formatting. The release converter build reported an unused helper.

### Repeating the pacing tests

Use the native hardware procedure above with Gtrace and Gfinal, stock profile and identical data. For each boot archive old control files, bench.trace, bench.out, render.bin and shot00.tga. Keep logs and generated data under ignored build directories.

1. Run turn 24 120 at the Bloc and Backlot poses above and Killhouse with 524 1040 300 90 0. Repeat with turn 48 120 to shift the window. Retain pose, program, field bins, held, hold_on, hold_off, extra_waits, free_slow, turn_hash, draw_hash and the other statistics listed above.
2. On a writable test setup, remove view.txt and join the local Shipment server using record 120 1200. Archive the completed files together. Wait for bench.out before collecting the binaries. Reject cancelled captures.
3. With no autojoin or server controls, set map.txt to mp_shipment, view.txt to 0 0 0 0 0 and bench.txt to replay 120 1200. Restore the same render.bin before each offline boot. The pose line activates offline mode, the recording supplies the camera. Use Gprev/Gtrace for renderer comparisons and Gtrace/Gfinal for pacing.
4. From the repository root, verify the live folder and both replay output folders with scripts/bench_trace.py. Use --clip-pruning with compare_bench.py only when crossing the prop optimization. The scripts check field totals, trace continuity, CRC, per-frame counts and flip timestamps. Keep the offline endpoint and workload checks alongside the trace.

```powershell
./scripts/bench_maps.ps1 -Stage build/shots/run -Variant Gtrace -Maps mp_shipment -Mode replay -Warmup 120 -Frames 1200 -ReplayFile build/shots/live/render.bin
./scripts/bench_maps.ps1 -Stage build/shots/run -Variant Gfinal -Maps mp_shipment -Mode replay -Warmup 120 -Frames 1200 -ReplayFile build/shots/live/render.bin
python -B scripts/bench_trace.py --match build/shots/live build/shots/run/Gtrace/mp_shipment build/shots/run/Gfinal/mp_shipment --csv build/shots/frames.csv
python -B scripts/compare_bench.py build/shots/run Gtrace Gfinal --maps mp_shipment
```

## Local sweep

Use an isolated directory under `build/shots` with one development ELF per variant and a shared staged `cod4ps2` tree. Leave out profile, server, test controls and old output. Build development variants by copying `ps2.yaml` to a separate config in the repository root and adding `-DCOD4PS2_DEV` under cflags. Add `-DCOD4PS2_COMPACT_TAGS` only for C. Build with `ps2build build -c ps2.dev.yaml -o build/dev`. Preserve the archived A for comparisons. The map script uses the PCSX2 portable logs directory and `PCSX2_DIR` or the existing project default.

```powershell
./scripts/bench_maps.ps1 -Stage build/shots/run -Variant B
./scripts/bench_maps.ps1 -Stage build/shots/run -Variant C
python -B scripts/compare_bench.py build/shots/run B C > build/shots/results.csv
```

For additional coverage use a new variant filename for each pass, `-Maps mp_bloc -Pose '1744 -5824 188 180 85'` and optionally `-Mode adaptive`. The comparator checks matching pose, mode, duration, video, program, field histogram, VU work, buffer bounds, arena failures and exact RGB. Keep identical staged assets and compare hashes independently. Inspect the log for warnings. The complete matrix still needs multiple indoor, roof, wall, foliage, decal, transparency and long-distance poses per map, turns, controlled dynamic workloads and hardware repetitions.
