# Architecture

Status key: **[done]** implemented and exercised in PCSX2, **[planned]** designed only.

## Split

```
PC (Rust, cod4-decomp crates)                      PS2 (C99, PS2Build / gcc 15 EE toolchain)
 tools/asset_converter  -> *.pak (local, ignored)   src/  native runtime
 cod4e-server (pinned)  <---- UDP, native proto --> src/network [planned]
```

The PC side reads the user's CoD4 1.7 install (`main/*.iwd`, `zone/<lang>/*.ff`) through cod4-decomp's `assets` crate, and
writes PS2-sized packs. The PS2 never parses FastFiles, IWD/zip, wavelet IWI or MP3. The dedicated server (authoritative
simulation, GSC, bots) stays on the PC; the PS2 is a prediction + presentation client.

## Runtime layers (src/)

| Dir | Role | State |
|---|---|---|
| core/ | types, EE cycle counter | [done] |
| memory/ | fixed arenas, high-water marks, frame scratch | [done] |
| platform/ | gsKit display init, DualShock 2 pad (rom0 SIO2MAN/PADMAN) | [done] |
| filesystem/ | device-prefix root from argv[0] (host:, mass:, cdrom0:, ...), arena reads | [done] (loose files only; no packs yet) |
| renderer/ | M1: CPU transform + gsKit textured triangles, near/guard-band clipping, per-face lighting | [done] placeholder |
| debug/ | overlay with 5x7 font as GS sprites; FPS, frame ms, arenas, VRAM, tris, pad, fs | [done] |
| world/ collision/ gameplay/ weapons/ animation/ | adapted from cod4-decomp `sim` (cm, pm, weapon, skel) | [planned] |
| network/ | NETMAN/lwIP non-blocking UDP, netchan, snapshots, usercmd | [planned] |
| audio/, iop/ | SPU2 ADPCM via IOP module (Polaris `dsrsnd` as the model) | [planned] |
| ui/ | HUD and menus | [planned] |
| vu/ | VU1 microprograms (`.vsm` is supported by PS2Build's dvp-as) | [planned] |

## Frame loop [done]

Real time is measured with COP0 Count. Simulation runs in fixed 1/60 s ticks from an accumulator (max 5 catch-up ticks, dt
clamped to 0.25 s), independent of render rate; input is polled once per rendered frame. Draw phase writes packets; it does not
change game state (Polaris' simulate/emit rule, adopted).

## Renderer direction

The M1 CPU path exists to get geometry on screen and to give the overlay something to measure. It has known flaws (affine
texturing, whole-quad tiling to hide it, no PVS). The real renderer follows Polaris: prebuilt VIF/GIF packets from the
converter, VU1 transform with ST/Q (perspective-correct) texturing, an order table that is the only thing that kicks DMA, a
VRAM owner budget. We re-implement against our own formats rather than importing Polaris' DS-specific world streamer.

## What is reused from where (Milestone 0 conclusions)

From **cod4-decomp** (GPL-3.0-only, translation allowed): `assets` (zone/FF, IWD/vfs, IWI) used directly by the Rust converter;
`sim::cm` (clipmap, trace, capsule), `sim::pm` (movement), `sim::weapon`, `sim::skel` are the specification to translate to C;
`net` (usercmd, snapshot, netchan, `oob::PROTOCOL = 28`) is the protocol spec; `server` runs on the PC unchanged. Its crates
`render`, `client`, `audio`, `sm3`, `wgpu`/cpal use are desktop-only and are not brought over.

From **Polaris** (GPL-3.0): memory-region discipline, order table, GS register/VRAM ownership headers, VU1 program generation
approach, pack format with LZ4 + async IOP reads, IOP disc/sound module, scripted headless PCSX2 test runner. Not reused:
world-block streamer, ESD/Lua/EMEVD, enemy AI, DS gameplay.

From **CoD4x** (reference only): nothing copied.

## Toolchain

PS2Build v2026.11.11 (`ps2.yaml`, ninja, `mips64r5900el-ps2-elf-gcc` 15.x, `-O2`). IRX modules come from the BIOS (`rom0:`).
Note `uint32_t` is `unsigned long` on the EE toolchain; use `u32` where SDK/gsKit APIs expect `unsigned int`.
