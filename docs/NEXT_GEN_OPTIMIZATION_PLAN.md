# Renderer priorities after 0.0.13

Work began at `8c9be89e8abfc92e6c26a1566f0234f9bba8218f`. The initial status had 129 entries including the supplied prompt. The local status, original ELF, both converted data layouts, hashes, unmodified development build and static inspection notes were retained under ignored build directories. Source and test inputs were left in place. The packaged 20-map set differs from the desktop Shipment fixture.

## Frame resource model

| Interval | Concurrent work | Limiting dependency to check |
|---|---|---|
| Receive, input and prediction | IOP DEV9 and SIF, EE receive queue, session decode, collision and simulation | Queue age and prediction corrections under load. Keep command timing and tick semantics. |
| Visibility and selection | EE reads RMS visibility row, tests sphere groups, sorts nearest-first, selects solids, cutouts and layers | Two stable radix passes. Preserve protection for geometry covering a player. |
| Packet build | EE tests clusters, constructs transformed constants, emits TTE tags, clips exceptional triangles | D-cache and stores. Chain overflow creates a forced drain. Dynamic tags remain live until DMA is done. |
| World execution | VIF1 unpacks into alternating halves, VU1 runs PIPE 2, GS consumes PATH1 and PATH2 | EE builds ahead or runs hidden-player traces. Charge idle wait only after subtracting that work. |
| Dynamic objects and interface | EE and VU0 body transforms, viewmodel cache, effects, HUD. IOP audio and background reads share bandwidth | Compete for memory, packet space and final PATH3 slot. Measure with clients before moving this work to VU1. |
| Submit and present | Wait for remaining VU1/GIF work, gsKit submission, optional field wait and flip | GS completion is unknown. COP0 timestamps bracket queue and flip calls. Preserve native mode and existing pacing. |

The EE has 16 KiB instruction cache, 8 KiB data cache and 16 KiB scratchpad. Two 64 KiB sort arrays already exceed any one of these. Reducing copies and shortening lifetimes helps without reserving scratchpad or increasing memory pressure. The 32 MiB RAM and 4 MiB VRAM budgets are separate. See [memory](MEMORY_BUDGET.md), [packet ownership](VU1_OPTIMIZATION.md) and [benchmark results](HARDWARE_BENCHMARKS.md).

## Prop work isolated

The F series traced the discrepancy below to nonclustered geometry. The default now tests prop groups and reuses world plane lengths. The fixed NTSC sample lowered work 6.5% against Epace, with higher mean observed DMA wait. Backlot still spent 14.070 ms constructing chains. Gprev/Gtrace compare the same renderer inputs with per-frame workload checks. Gtrace/Gfinal compare the old and updated hold entry rule. The captured burst ended 28 flips before hold entry. The [confirmation rule](HARDWARE_BENCHMARKS.md#recovered-bursts-and-renderer-replay) improved both tested warm-up lengths on Bloc and Backlot. Check sustained matches and bursts ending exactly on a window boundary on console. A full packet and input timeline is still needed for controlled live comparisons. Measure split-chain stalls on hardware before changing packet ownership. Check the mixed Countdown cadence and the two additional fields during the Backlot turn. Inspect prop groups with little rejection before spending more memory on narrower bounds. See [measurements](HARDWARE_BENCHMARKS.md#prop-clipping-and-view-constants).

## Follow-up on the EE fallback

D separates the clip transform and triangle costs, reuses plane bits, shrinks vertex storage and removes repeated polygon copies. The adaptive Bloc floor view still transforms 10,506 vertices to reach just 13 candidates. A tighter conservative classification could reduce that work. First count which cluster tests fail and compare against the complete EE reference across camera turns. Avoid per-triangle metadata until its cost fits the narrowest measured arena margin. Keep VU1 output ownership, the clipping budget and quality settings fixed.

## Evidence and sequence

The maintainer reported improved console playability from PIPE 2 and the adaptive solid cap. There are no controlled console figures here. The Bloc triangle cut damaged thin details, boundary-preserving decimation had little return, VU0 world clipping did not deliver a reproducible console win, and an SQ store experiment stalled. Keep these out of the default path. Verify the standing defaults in `profile_defaults`, `scene_set_fixes` and `scene_frame_time` when comparing old reports.

The current fixed-camera data shows large pose dependence. Backlot spent 14.368 ms constructing chains, Bloc spent 7.008 ms on clipping, and Bog spent 4.702 ms clipping out of 7.323 ms total work in PCSX2. Any attribution to actual silicon needs console waits and unpadded work. Test B against A first. Test C against B separately. The A/B/C sample alone supports no quality or pacing change. A later Crash regression prompted an [interval-based presentation test](HARDWARE_BENCHMARKS.md#presentation-control) with unchanged detail settings.

| Priority | Candidate | Benefit to test | Memory, risk and maintenance | Decision gate |
|---|---|---|---|---|
| 1 | H, scheduling | Reduce EE construction without changing pixels | Compact tags use existing buffers. Medium synchronization risk, small code change | Compare wait and work together on console. Check VIF faults and split-chain poses. |
| 2 | A, offline geometry | Remove startup clustering and repeated descriptor work | A second 16-byte stream per padded vertex costs MiB. High format and loader coupling | Inventory clipping consumers and measure peak loading RAM before designing a replacement. |
| 3 | F, per-map residency | Improve nearby texture clarity | Fixed VRAM, moderate converter effort, no gameplay reads | Rank with projected coverage, GS page and CLUT cost. Compare a matched reference and several views. |
| 4 | G, original lighting | Better shadow placement and indoor color | Vertex-only sampling has low runtime cost and high artifact risk | Check chart boundaries and tint provenance before changing any pack. |
| 5 | C, directional visibility | Lower large visibility lists | Extra rows cost cells × batches / 8 bytes per direction before compression. High correctness risk | Require conservative bounds and zero false negatives in ID comparisons. |
| 6 | B, specialized VU1 | Avoid unnecessary per-vertex work | Program selection and instruction memory cost. High validation effort | Measure safe run fraction and verify guard, fade, ADC and output ownership. |
| 7 | E, dynamic models | Reduce EE transforms in crowds | Competes with world VU1 and adds another packet format | Require multiplayer transform and wait evidence. |
| 8 | D, reconstruction | Improve strip connectivity across compatible planar faces | High tool complexity and seam risk | Preserve UV, tint, material and collision boundaries. Compare silhouette and layer order. |

The [OpenGOAL Tfrag analysis](https://opengoal.dev/docs/porting-info/drawable_and_tfrag/porting_tfrag/) describes linked rendering buckets in Jak. This suggests separating offline descriptors from submission, subject to this engine's different ownership and clipping needs. [PS2Build's optimization guide](https://ps2build.dev/guide/optimization), [gsKit](https://github.com/ps2dev/gsKit), [PS2SDK](https://github.com/ps2dev/ps2sdk) and [PS2 architecture overview](https://www.copetti.org/writings/consoles/playstation-2/) inform the resource model. No proprietary game implementation or commercial throughput claims are assumed.
