# Why this is hard: the PlayStation 2 against Call of Duty 4

Call of Duty 4: Modern Warfare was built for hardware that arrived seven years after the PlayStation 2. CoD4PS2 plays its multiplayer on the PS2 anyway. This document sets out what the console has, what the game expects, and how that shapes what you see on screen.

Figures for the PS2 are the commonly published specifications of the console. Figures for the PC are the **published minimum requirements** printed for the game and are approximate: they differ slightly between sources. Measurements of this project are labelled where they were taken (mostly PCSX2, the emulator; the maintainer's console results are described only as the maintainer's own observations). Nothing here is a hardware benchmark.

## 1. The two machines side by side

| | CoD4 PC, lowest published setting (2007) | PlayStation 2 (2000) | Ratio |
|---|---|---|---|
| CPU | Pentium 4 2.4 GHz or Athlon 64 2800+, out-of-order, hardware floating point with full IEEE behaviour | MIPS R5900 "Emotion Engine", **294.9 MHz**, in-order, single-precision FPU | about 8x the clock, and far more work per clock |
| Main memory | 512 MB (Windows XP) | **32 MB** RDRAM | 16x |
| Graphics memory | 64 MB card (GeForce 6600 or Radeon 9800 class) | **4 MB** embedded in the Graphics Synthesizer | 16x |
| Graphics API | DirectX 9, programmable pixel and vertex shaders | None: fixed-function rasteriser, no shaders | |
| Storage for the game | about 8 GB installed | about 300 MB converted, read from USB or a memory-card device | 25x or more |
| Audio | Many mixed channels, compressed streams | 48 voices on the sound chip, 2 MB of sound memory | |
| Network | Any Ethernet or broadband | 10/100 adapter, an IOP processor of 36.9 MHz drives the stack | |
| Display | Up to the monitor's resolution | 640x448 or less in practice, interlaced or progressive | |

The PC's memory and graphics memory are each sixteen times the PS2's. The PS2 also has to hold the program, the world, the textures, the players, the audio and the network stack in the same 32 MB, and the graphics chip's 4 MB has to hold the frame, the depth buffer and every texture visible at once.

## 2. How the PS2 is built

### Emotion Engine (EE)

- A MIPS R5900 core at 294.9 MHz with 16 KB of instruction cache, 8 KB of data cache and a 16 KB scratchpad.
- The floating point unit handles single precision only, without full IEEE rules (no denormals, no NaN, simplified rounding). Code that was written for a PC has to be checked for this.
- **Two vector units.** VU0 (4 KB micro memory, 4 KB data) can help the CPU. VU1 (16 KB micro memory, 16 KB data) is the one that transforms and lights vertices and builds the packets the graphics chip draws. They are programmed by hand in assembly. There is no compiler and no shader language.
- 32 MB of RDRAM shared by everything the EE does.

### Graphics Synthesizer (GS)

- 147.5 MHz, 16 pixel pipelines, 4 MB of embedded memory with very high bandwidth.
- It **only rasterises**: triangles, lines and sprites in, pixels out. It does not transform vertices, light them, clip them or do anything per pixel but texturing, fog and fixed blending.
- Coordinates are 12.4 fixed point inside a 4096 by 4096 window, so triangles that leave it must be clipped by the EE or VU1 first.
- Textures are 4-bit or 8-bit paletted, 16-bit or 32-bit colour, with no hardware texture compression. A texture has to be fully in the 4 MB to be used.
- The 4 MB is shared: with two 16-bit 512x448 draw buffers and a 16-bit depth buffer the frame already takes 1,344 KiB, leaving about 2.7 MB for every texture on screen.

### The I/O processor and sound

- A 36.9 MHz MIPS processor with 2 MB runs the USB, the network adapter and the file access. Everything the EE reads from USB goes through it.
- The sound chip has its own 2 MB for samples.

## 3. What the game needs and what that costs

| Need | PC version | PS2 reality |
|---|---|---|
| Per-pixel lighting, normal maps, specular, bump | Pixel shaders | Not possible. The PS2 draws one lit texture. Lighting is baked into vertex colours by the converter. |
| Textures | DXT-compressed, 512x512 or larger, many at once | Paletted 4 and 8-bit textures, reduced in size. Only a few dozen fit in the 4 MB at once. |
| World geometry | Hundreds of thousands of triangles | Tens of thousands, culled into small clusters so most are never sent. |
| Players | High-detail models with skeletal animation | About 1,700 triangles close up, 900 at a distance, with simplified animation. |
| Depth | 24-bit | 16-bit. That is why distant surfaces can shimmer or flicker. |
| Post effects, shadows, bloom | Shaders | Not used. A few flat tints and sprites only. |
| Network | Unlimited | A 36.9 MHz co-processor, no hardware offload, one packet at a time. |

## 4. Why it looks the way it does

- **Flat, soft textures.** The graphics chip cannot hold the game's texture set. They are reduced to 4 and 8-bit palettes and smaller sizes to fit in about 2.7 MB. The conversion is done once, on your PC.
- **No lightmaps and no shadows.** Lighting is baked into vertex colours, with a mild tint. The PC game's lighting needs shaders the PS2 does not have.
- **Simple props and missing small detail.** Props and decals give up detail when a frame runs slow, and distant detail is dropped by design. This is the price of keeping 30 frames per second.
- **Simpler player bodies.** About 1,700 triangles within a few metres, 900 beyond, and a red marker if a player's file is missing.
- **Shimmering far away.** 16-bit depth has too few steps for distant geometry.
- **Frame rate between 20 and 30.** The EE and VU1 can only transform so many vertices each frame. The heaviest maps need the world drawn in clusters and clusters skipped.
- **No mantle, few animations, no voice chat.** There is no memory or CPU time to spare for them.

## 5. How the project fits

All of this runs inside 32 MB. From [MEMORY_BUDGET.md](MEMORY_BUDGET.md): about 25 MB of one block is split into a permanent area (3.5 MB), a per-map area (about 20 MB), a texture area and two frame areas, and a margin of about 4 MB is kept for the system, stacks and the sound and network modules. There is no memory allocation in the frame loop.

The main techniques:

- **Convert on the PC, run on the PS2.** The converter reads your copy of the game and writes data in the PS2's own shapes. The console never parses the game's archives, images, models or sounds.
- **The vector units do the transforms.** The world goes through VU1; player bodies use VU0.
- **Cull before sending.** The world is split into small clusters; clusters that face away or are off screen are never submitted.
- **Level of detail by distance and by load.** Players, props and decals simplify when far away or when a frame is slow.
- **Prediction on the console, the server on the PC.** The match itself (rules, hit detection, scripts) runs on a CoD4x server. The PS2 predicts the player's own movement, draws the world, and decodes snapshots. See [ARCHITECTURE.md](ARCHITECTURE.md) and [NETWORK_PROTOCOL.md](NETWORK_PROTOCOL.md).

A note on what happened once: version 0.0.9 grew the program image by about 51 KB and booted on the emulator but not on the maintainer's console. The margin of free memory was only some 140 KB before, and the console's was smaller than the emulator's. Version 0.0.10 moved the data out of the image and trimmed a map area, and ran. The lesson is that in 32 MB a few tens of kilobytes matter.

## 6. How impressive is it, honestly

A fair statement is that a game made for a machine with sixteen times the memory and a programmable graphics pipeline now runs its multiplayer, at reduced fidelity, on a console from 2000. It is not the same game: the graphics are simpler, the frame rate is lower, and the match logic lives on a PC server. It is also an early, rough preview, tested on one console. The numbers in this document explain why the compromises are there, and the [known issues](KNOWN_ISSUES.md) list what is still missing.

## Sources

- Published PS2 specifications (Sony's technical documentation as widely reproduced; the EE, GS and IOP figures above).
- CoD4's published box requirements for 2007, approximate; sites quote them slightly differently.
- This repository: [MEMORY_BUDGET.md](MEMORY_BUDGET.md), [PERFORMANCE.md](PERFORMANCE.md), [OPTIMIZATION_REPORT.md](OPTIMIZATION_REPORT.md), [HARDWARE_OPTIMIZATION_RESEARCH.md](HARDWARE_OPTIMIZATION_RESEARCH.md).
