/* Rendering look switch. GFX_CLASSIC=1 (default): flat 1.2x tint and no mip-maps, the look the user asked to go back to after the lit / mip-mapped
 * variant was judged worse by eye. GFX_CLASSIC=0: view-independent sun shading and mip chains. Depth is 16-bit either way.
 * Maps converted since 2026-12-08 carry smooth per-vertex light in their tints, which the flat tint passes through. SPDX-License-Identifier: GPL-3.0-only */
#ifndef LOOK_H
#define LOOK_H
#ifndef GFX_CLASSIC
#define GFX_CLASSIC 1
#endif
#endif
