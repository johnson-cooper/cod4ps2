/* CoD4PS2 - textured Gouraud (s,t,q) triangle lists written straight into the gsKit queue or an own buffer.
 *
 * gsKit_prim_list_triangle_goraud_texture_stq_3d sends TEX0, PRIM and then 48 bytes a vertex as address/data pairs, copied from the
 * caller's array. Here the same registers are written with the same values and in the same order, but the vertices go as a REGLIST
 * (RGBAQ, ST, XYZ2: 24 bytes a vertex) straight to where the DMA reads them.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_GS_STQ_H
#define COD4PS2_GS_STQ_H

#include <gsKit.h>
#include <gsInline.h>

typedef u64 __attribute__((may_alias)) GsU64;   /* for reading the packed gsKit vertex types and writing packets */

#define GS_STQ_VERT_DWORDS 3u
/* Quadwords after the GIF tag for this many triangles (an odd count of doublewords is padded; the GIF drops the last half). */
#define GS_STQ_QWC(tris) ((9u * (tris) + 1u) / 2u)

/* The GIF tag of a list of `tris` triangles (at most 10922); the vertex data follows it, three doublewords each. */
static inline void gs_stq_tag(GsU64 *tag, unsigned tris)
{
    tag[0] = (u64)(3u * tris) | ((u64)1u << 15) | ((u64)1u << 58) | ((u64)GS_STQ_VERT_DWORDS << 60);   /* NLOOP, EOP, REGLIST, 3 registers */
    tag[1] = (u64)GS_RGBAQ | ((u64)GS_ST << 4) | ((u64)GS_XYZ2 << 8);
}

/* The filter, texture and primitive registers, queued as gsKit's list call does before its vertices. */
static inline void gs_stq_head(GSGLOBAL *gs, const GSTEXTURE *t)
{
    gsKit_set_texfilter(gs, t->Filter);
    int tw = 31 - __builtin_clz(t->Width), th = 31 - __builtin_clz(t->Height);
    if ((1u << tw) < t->Width) tw++;
    if ((1u << th) < t->Height) th++;
    u64 tex0 = (u64)(t->Vram / 256u) | ((u64)t->TBW << 14) | ((u64)t->PSM << 20) | ((u64)tw << 26) | ((u64)th << 30) | ((u64)gs->PrimAlphaEnable << 34);
    if (t->VramClut) tex0 |= ((u64)(t->VramClut / 256u) << 37) | ((u64)t->ClutPSM << 51) | ((u64)t->ClutStorageMode << 55) | ((u64)1u << 61);
    GsU64 *p = (GsU64 *)gsKit_heap_alloc(gs, 2, 32, GIF_AD);
    p[0] = (u64)2u | ((u64)1u << 15) | ((u64)1u << 60);   /* two address/data pairs, packed */
    p[1] = GIF_AD;
    p[2] = tex0;
    p[3] = GS_TEX0_1 + gs->PrimContext;
    p[4] = 0x1bu | ((u64)gs->PrimFogEnable << 5) | ((u64)gs->PrimAlphaEnable << 6) | ((u64)gs->PrimAAEnable << 7) | ((u64)gs->PrimContext << 9);   /* triangle, Gouraud, textured, STQ */
    p[5] = GS_PRIM;
}

#endif
