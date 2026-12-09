/* CoD4PS2 - VU1 world renderer, EE side. See vu1_world.vsm for the microprogram and docs/PERFORMANCE.md for measurements.
 * SPDX-License-Identifier: GPL-3.0-only */
#include "core/look.h"
#include "renderer/vu1_world.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <gsInline.h>

#include "debug/perf.h"
#include "renderer/strip.h"
#include "renderer/vu1.h"
#include "renderer/vu1_world_code.h"
#include "renderer/vu1_world_fast_code.h"
#include "renderer/vu1_world_strip_code.h"

#define VU_LIGHT_GAIN 1.8f      /* the converter has no lightmaps yet: textures alone look dark next to the original, so brighten the static light */
#define T_MAX 24u                /* triangles per VU run (fills one half of the double buffer) */
#define BUF_OFFSET 433           /* qwords per buffer: 72 pos + 72 uv + 72 col + 1 tag + 9 * 24 output + 0 spare */
#define CONST_ADDR 900u
#define MAX_BATCHES_PER_CHAIN 1400u
#define BLK_QW 17u   /* per batch: 7 QW of GS state (tag + 6 registers) + 10 QW of VU constants */
#define TAG_CAP 14000u

typedef struct __attribute__((aligned(16))) { uint32_t w[4]; } QW;

static uint8_t *g_pos, *g_uv, *g_col;     /* unrolled streams: 8 / 4 / 4 bytes per vertex, 3 vertices per triangle */
/* With g_strips the streams hold triangle strips instead (renderer/strip.c), and g_first and g_tris count vertices. Chosen when
 * the streams are built: there is no memory to keep both. */
static int g_strips, g_want_strips = 1;
static uint32_t *g_first;                 /* per batch: first padded triangle in the streams */
static uint32_t *g_tris;                  /* per batch: padded triangle count (multiple of 4) */
static uint32_t g_n_batches, g_total_tris;
static int g_ox0, g_oy0;                  /* GS vertex coordinate of screen position (0, 0) in 12.4 fixed point */

static DmaTag *g_tags;
static QW *g_blk;
/* Where those two are written. They are only ever written (and read by DMA), so with g_uncached the writes go through the
 * uncached accelerated segment: gathered into bursts, with no cache line fetched first only to be overwritten. */
static DmaTag *g_tags_w;
static QW *g_blk_w;
static int g_uncached;
static unsigned g_start;                   /* first tag of the chain being built: earlier chains of the frame may still be drawing */
static int g_skip_same;                    /* leave out GS state equal to the previous batch's */
static uint64_t g_last_state[6];
static int g_have_state;
static int g_fast_code;                    /* the paired microprogram (vu1_world_fast.vsm) */
static unsigned g_ntags, g_nblk, g_stat_tris, g_stat_chunks, g_stat_batches, g_pend_tris, g_pend_chunks, g_pend_batches;

void vu1w_stats_reset(void) { g_stat_tris = g_stat_chunks = g_stat_batches = 0; }
unsigned vu1w_stat_tris(void) { return g_stat_tris; }
unsigned vu1w_stat_chunks(void) { return g_stat_chunks; }
unsigned vu1w_stat_batches(void) { return g_stat_batches; }

/* ------------------------------------------------------------------ stream construction */

/* Static light for the unlit mesh (the lightmaps are not decoded yet): a fixed sun from above and the side plus a floor of ambient. */
float vu1w_static_shade(const float n[3])
{
    if (GFX_CLASSIC) return 1.0f / 1.8f * 1.2f;   /* flat 1.2x tint (with VU_LIGHT_GAIN) */
    const float L[3] = { 0.30f, 0.20f, 0.93f };
    float d = -(n[0] * L[0] + n[1] * L[1] + n[2] * L[2]);   /* the cross product of the winding-normalised triangles points inward (measured: ground rendered dark) */
    if (d < 0.0f) d = 0.0f;
    return (0.62f + 0.38f * d) * 0.80f;   /* up-facing 0.80 (the old flat gain was 0.667), faces turned from the sun 0.50; depends on the world normal only, never the camera */
}

#define UCAB(p) ((void *)(((uintptr_t)(p) & 0x0FFFFFFFu) | 0x30000000u))

static void write_through(void)
{
    g_tags_w = g_uncached && g_tags ? (DmaTag *)UCAB(g_tags) : g_tags;
    g_blk_w = g_uncached && g_blk ? (QW *)UCAB(g_blk) : g_blk;
}

void vu1w_set_uncached(int on)
{
    if (on == g_uncached) return;
    vu1_wait(PERF_WAIT_VU);
    g_uncached = on;
    vu1_flush_cache();
    write_through();
}

void vu1w_set_strips(int on) { g_want_strips = on; }

/* Blended surfaces must keep the order they are listed in. */
static int keeps_order(const Rms *r, const RmsBatch *b) { return (r->materials[b->material].flags & (RMS_MF_DECAL | RMS_MF_BLEND)) != 0; }

/* The streams of a batch's n strip vertices. A vertex's colour is its own tint times the flat light, so shared corners agree. */
static void fill_strip(const Rms *r, uint32_t bi, const uint16_t *vert, const uint8_t *flag, unsigned n)
{
    static const float up[3] = { 0.0f, 0.0f, 1.0f };
    const RmsBatch *b = &r->batches[bi];
    const RmsVert *bv = r->verts + b->first_vert;
    const uint32_t mfl = r->materials[b->material].flags;
    const int valpha = (mfl & (RMS_MF_DECAL | RMS_MF_BLEND)) && !(mfl & RMS_MF_ADD);
    const float sh = vu1w_static_shade(up) * 0.5f * VU_LIGHT_GAIN;
    uint16_t *op = (uint16_t *)(g_pos + (size_t)g_first[bi] * 8);
    int16_t *ou = (int16_t *)(g_uv + (size_t)g_first[bi] * 4);
    uint8_t *oc = g_col + (size_t)g_first[bi] * 4;
    for (unsigned i = 0; i < n; i++) {
        const RmsVert *v = &bv[vert[i]];
        op[4 * i] = v->p[0]; op[4 * i + 1] = v->p[1]; op[4 * i + 2] = v->p[2]; op[4 * i + 3] = flag[i];
        ou[2 * i] = v->uv[0]; ou[2 * i + 1] = v->uv[1];
        for (int k = 0; k < 3; k++) {
            const int q = (int)(v->c[k] * sh + 0.5f);
            oc[4 * i + k] = (uint8_t)(q > 255 ? 255 : q);
        }
        oc[4 * i + 3] = valpha ? (uint8_t)((v->c[3] + 1) >> 1) : 0x80;
    }
}

int vu1w_init(GSGLOBAL *gs, Arena *perm, const Rms *r)
{
    g_strips = g_want_strips && GFX_CLASSIC;   /* the other look lights each face by itself: corners could not be shared */
    g_n_batches = r->n_batches;
    g_first = (uint32_t *)arena_alloc(perm, sizeof(uint32_t) * (g_n_batches + 1), 16);
    g_tris = (uint32_t *)arena_alloc(perm, sizeof(uint32_t) * (g_n_batches + 1), 16);
    if (!g_first || !g_tris)
        return 0;
    /* Strips are worked out once. Until the streams are allocated their size is not known, so the result waits at the far end of
     * the arena, which is left free again afterwards: the streams and it together are smaller than the lists' streams. */
    uint16_t *s_vert = NULL;
    uint8_t *s_flag = NULL;
    if (g_strips) {
        size_t bound = 0;
        for (uint32_t i = 0; i < g_n_batches; i++) bound += r->batches[i].n_indices + 8u;   /* every triangle on its own, padded */
        const size_t need = (bound * 3u + 63u) & ~(size_t)63u;
        if (need + 64u > perm->size - perm->used) g_strips = 0;
        else {
            uint8_t *end = (uint8_t *)(((uintptr_t)perm->base + perm->size - need) & ~(uintptr_t)15u);
            s_vert = (uint16_t *)(void *)end;
            s_flag = end + bound * 2u;
        }
    }
    uint32_t total = 0;
    for (uint32_t i = 0; i < g_n_batches; i++) {
        const RmsBatch *b = &r->batches[i];
        uint32_t t = b->n_indices / 3;
        g_first[i] = total;
        g_tris[i] = g_strips ? strip_build(r->indices + b->first_index, t, keeps_order(r, b), s_vert + total, s_flag + total) : (t + 3u) & ~3u;
        total += g_tris[i];
    }
    g_total_tris = total;
    const size_t corners = g_strips ? total : (size_t)total * 3;
    g_pos = (uint8_t *)arena_alloc(perm, corners * 8, 64);
    g_uv = (uint8_t *)arena_alloc(perm, corners * 4, 64);
    g_col = (uint8_t *)arena_alloc(perm, corners * 4, 64);
    g_tags = (DmaTag *)arena_alloc(perm, sizeof(DmaTag) * TAG_CAP, 64);
    g_blk = (QW *)arena_alloc(perm, sizeof(QW) * BLK_QW * MAX_BATCHES_PER_CHAIN, 64);
    if (!g_pos || !g_uv || !g_col || !g_tags || !g_blk) {
        printf("vu1w: no memory for %u corners (%u KiB of streams, %u KiB of chain)\n", (unsigned)corners, (unsigned)(corners * 16 / 1024),
               (unsigned)((sizeof(DmaTag) * TAG_CAP + sizeof(QW) * BLK_QW * MAX_BATCHES_PER_CHAIN) / 1024));
        return 0;
    }

    if (g_strips) {
        if (perm->base + perm->used > (uint8_t *)s_vert) { printf("vu1w: no room to build the strips\n"); return 0; }
        for (uint32_t bi = 0; bi < g_n_batches; bi++) fill_strip(r, bi, s_vert + g_first[bi], s_flag + g_first[bi], g_tris[bi]);
    } else
    for (uint32_t bi = 0; bi < g_n_batches; bi++) {
        const RmsBatch *b = &r->batches[bi];
        const RmsVert *bv = r->verts + b->first_vert;
        const uint16_t *ix = r->indices + b->first_index;
        const uint32_t nt = b->n_indices / 3;
        float ext[3];
        for (int k = 0; k < 3; k++) ext[k] = (b->maxs[k] - b->mins[k]) * (1.0f / 65535.0f);
        for (uint32_t t = 0; t < g_tris[bi]; t++) {
            uint16_t *op = (uint16_t *)(g_pos + (size_t)(g_first[bi] + t) * 24);
            int16_t *ou = (int16_t *)(g_uv + (size_t)(g_first[bi] + t) * 12);
            uint8_t *oc = g_col + (size_t)(g_first[bi] + t) * 12;
            if (t >= nt) {   /* padding: three copies of one vertex = zero area, culled by the microprogram */
                const RmsVert *v = &bv[ix[3 * (nt - 1)]];
                for (int j = 0; j < 3; j++) {
                    op[4 * j] = v->p[0]; op[4 * j + 1] = v->p[1]; op[4 * j + 2] = v->p[2]; op[4 * j + 3] = 0;
                    ou[2 * j] = v->uv[0]; ou[2 * j + 1] = v->uv[1];
                    oc[4 * j] = oc[4 * j + 1] = oc[4 * j + 2] = 0; oc[4 * j + 3] = 0x80;
                }
                continue;
            }
            const RmsVert *v[3] = { &bv[ix[3 * t]], &bv[ix[3 * t + 1]], &bv[ix[3 * t + 2]] };
            float w[3][3];
            for (int j = 0; j < 3; j++)
                for (int k = 0; k < 3; k++) w[j][k] = v[j]->p[k] * ext[k];   /* origin cancels in the differences */
            float a[3] = { w[1][0] - w[0][0], w[1][1] - w[0][1], w[1][2] - w[0][2] };
            float c[3] = { w[2][0] - w[0][0], w[2][1] - w[0][1], w[2][2] - w[0][2] };
            float n[3] = { a[1] * c[2] - a[2] * c[1], a[2] * c[0] - a[0] * c[2], a[0] * c[1] - a[1] * c[0] };   /* CoD4 world, outward */
            float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 1e-12f) { n[0] /= len; n[1] /= len; n[2] /= len; } else { n[0] = n[1] = 0.0f; n[2] = 1.0f; }
            const uint32_t mfl = r->materials[b->material].flags;
            const int valpha = (mfl & (RMS_MF_DECAL | RMS_MF_BLEND)) && !(mfl & RMS_MF_ADD);   /* blended decals: vertex alpha weights the blend */
            const float sh = vu1w_static_shade(n) * 0.5f * VU_LIGHT_GAIN;   /* tint 0..255 x light -> modulate range 0..0x80 (0xFF = 2x on the GS) */
            for (int j = 0; j < 3; j++) {
                op[4 * j] = v[j]->p[0]; op[4 * j + 1] = v[j]->p[1]; op[4 * j + 2] = v[j]->p[2]; op[4 * j + 3] = 0;
                ou[2 * j] = v[j]->uv[0]; ou[2 * j + 1] = v[j]->uv[1];
                for (int k = 0; k < 3; k++) {
                    int q = (int)(v[j]->c[k] * sh + 0.5f);
                    oc[4 * j + k] = (uint8_t)(q > 255 ? 255 : q);
                }
                oc[4 * j + 3] = valpha ? (uint8_t)((v[j]->c[3] + 1) >> 1) : 0x80;
            }
        }
    }
    vu1_flush_cache();   /* also: no cache line of the chain arrays may be left to be written back over uncached writes */
    write_through();

    g_ox0 = gsKit_float_to_int_x(gs, 0.0f);
    g_oy0 = gsKit_float_to_int_y(gs, 0.0f);
    int sx = gsKit_float_to_int_x(gs, 1.0f) - g_ox0, sy = gsKit_float_to_int_y(gs, 1.0f) - g_oy0;
    printf("vu1w: %u batches, %u %s, streams %u KiB, GS offset (%d,%d), unit %d/%d\n", (unsigned)g_n_batches, (unsigned)total,
           g_strips ? "strip vertices" : "padded triangles", (unsigned)(corners * 16u / 1024u), g_ox0, g_oy0, sx, sy);
    return sx == 16 && sy == 16;
}

/* ------------------------------------------------------------------ chain building */

static int push(uint64_t tag, uint32_t v0, uint32_t v1)
{
    if (g_ntags >= TAG_CAP)
        return 0;
    g_tags_w[g_ntags].tag = tag;
    g_tags_w[g_ntags].vif[0] = v0;
    g_tags_w[g_ntags].vif[1] = v1;
    g_ntags++;
    return 1;
}

void vu1w_set_skip_same(int on) { g_skip_same = on; }
void vu1w_set_fast(int on) { g_fast_code = on; }

const uint8_t *vu1w_colors(uint32_t bi) { return g_strips ? NULL : g_col + (size_t)g_first[bi] * 12; }

void vu1w_begin(void)
{
    /* While the previous chain is drawing, the next one is written behind it; the arrays start over when nothing is in flight,
     * or when little room is left. */
    if (vu1_busy() && (g_ntags + TAG_CAP / 8u > TAG_CAP || g_nblk + BLK_QW * 64u > BLK_QW * MAX_BATCHES_PER_CHAIN))
        vu1_wait(PERF_WAIT_VU);
    if (!vu1_busy()) g_ntags = g_nblk = 0;
    g_start = g_ntags;
    g_have_state = 0;
    g_pend_tris = g_pend_chunks = g_pend_batches = 0;
    const uint32_t *code = g_strips ? vu1_world_strip_code : g_fast_code ? vu1_world_fast_code : vu1_world_code;
    const unsigned n_instr = (unsigned)(g_strips ? sizeof vu1_world_strip_code : g_fast_code ? sizeof vu1_world_fast_code : sizeof vu1_world_code) / 8u;
    push(DMATAG((n_instr + 1u) / 2u, DMA_ID_REF, code), VIF_NOP, VIF_MPG(n_instr, 0));
    push(DMATAG(0, DMA_ID_CNT, 0), VIF_BASE(0), VIF_OFFSET(BUF_OFFSET));
    push(DMATAG(0, DMA_ID_CNT, 0), VIF_STCYCL(1, 1), VIF_NOP);
}

static void setv(QW *q, float x, float y, float z, float w)
{
    memcpy(&q->w[0], &x, 4); memcpy(&q->w[1], &y, 4); memcpy(&q->w[2], &z, 4); memcpy(&q->w[3], &w, 4);
}

static void cam_of(const Vu1View *v, const float s[3], float out[3])
{
    float d[3] = { s[0] - v->pos[0], s[1] - v->pos[1], s[2] - v->pos[2] };
    out[0] = d[0] * v->right[0] + d[1] * v->right[1] + d[2] * v->right[2];
    out[1] = d[0] * v->up[0] + d[1] * v->up[1] + d[2] * v->up[2];
    out[2] = d[0] * v->fwd[0] + d[1] * v->fwd[1] + d[2] * v->fwd[2];
}

/* Is the whole batch box in front of the near limit and inside the guard band? Tested from the box's camera-space centre and
 * half extents (slightly stricter than testing the eight corners, and much cheaper). */
int vu1w_batch_safe(const Vu1View *v, const RmsBatch *b)
{
    const float h = 0.5f * v->world_scale;
    const float ctr[3] = { (b->mins[0] + b->maxs[0]) * h, (b->mins[2] + b->maxs[2]) * h, (b->mins[1] + b->maxs[1]) * h };
    const float ex = (b->maxs[0] - b->mins[0]) * h, ey = (b->maxs[2] - b->mins[2]) * h, ez = (b->maxs[1] - b->mins[1]) * h;
    float c[3];
    cam_of(v, ctr, c);
    const float ax = fabsf(v->right[0]) * ex + fabsf(v->right[1]) * ey + fabsf(v->right[2]) * ez;
    const float ay = fabsf(v->up[0]) * ex + fabsf(v->up[1]) * ey + fabsf(v->up[2]) * ez;
    const float az = fabsf(v->fwd[0]) * ex + fabsf(v->fwd[1]) * ey + fabsf(v->fwd[2]) * ez;
    const float z = c[2] - az;
    if (z < v->near_z * 1.02f) return 0;
    if ((fabsf(c[0]) + ax) * v->fx > v->guard_px * z * 0.98f) return 0;
    return (fabsf(c[1]) + ay) * v->fy <= v->guard_px * z * 0.98f;
}

static void adpair(QW *q, uint64_t data, uint32_t reg)
{
    q->w[0] = (uint32_t)data; q->w[1] = (uint32_t)(data >> 32); q->w[2] = reg; q->w[3] = 0;
}

int vu1w_add_batch(const Vu1View *v, const Rms *r, uint32_t bi, const Vu1Mat *m)
{
    const RmsBatch *b = &r->batches[bi];
    const uint32_t ntri = g_tris[bi];
    if (ntri == 0)
        return 1;
    const uint32_t per_run = g_strips ? STRIP_RUN : T_MAX;   /* ntri counts vertices with strips */
    const uint32_t chunks = (ntri + per_run - 1u) / per_run;
    if (g_nblk + BLK_QW > BLK_QW * MAX_BATCHES_PER_CHAIN || g_ntags + 3u + 5u * chunks + 2u > TAG_CAP)
        return 0;
    QW *blk = &g_blk_w[g_nblk];   /* written in address order, never read */
    g_nblk += BLK_QW;

    /* GS state: TEX0, TEX1, MIPTBP1, CLAMP, TEST, ALPHA as one A+D packet (tag + 6 registers). */
    blk[0].w[0] = 6u | 0x8000u; blk[0].w[1] = 1u << 28; blk[0].w[2] = 0xEu; blk[0].w[3] = 0;
    adpair(&blk[1], m->tex0, 0x06);
    adpair(&blk[2], m->tex1, 0x14);
    adpair(&blk[3], m->clamp, 0x08);
    adpair(&blk[4], m->test, 0x47);
    adpair(&blk[5], m->alpha, 0x42);
    adpair(&blk[6], m->miptbp1, 0x34);

    /* Constants (VU data memory 900..909). */
    QW *k = &blk[7];
    const float S = v->world_scale;
    float ext[3];
    for (int i = 0; i < 3; i++) ext[i] = (b->maxs[i] - b->mins[i]) * (1.0f / 65535.0f);
    /* Batch-local integer axes (px, py, pz) in CoD4 world map to scene axes (0, 2, 1). */
    const int axis[3] = { 0, 2, 1 };
    const float *basis[3] = { v->right, v->up, v->fwd };   /* camera x, y, z rows of the rotation */
    for (int c = 0; c < 3; c++) {
        const int sa = axis[c];
        const float f = S * ext[c];
        const float cx = basis[0][sa] * f, cy = basis[1][sa] * f, cz = basis[2][sa] * f;
        setv(&k[c], 16.0f * v->fx * cx, -16.0f * v->fy * cy, 0.0f, cz);
    }
    {
        float o[3] = { b->mins[0] * S, b->mins[2] * S, b->mins[1] * S }, c0[3];
        cam_of(v, o, c0);
        setv(&k[3], 16.0f * v->fx * c0[0], -16.0f * v->fy * c0[1], v->zb, c0[2]);
    }
    setv(&k[4], b->uv_scale[0], b->uv_scale[1], 1.5f, 0.0f);   /* z: the strip program's winding factor */
    k[5].w[0] = 0;
    const uint64_t prim = g_strips ? (m->prim & ~(uint64_t)7u) | 4u : m->prim;   /* 4 = triangle strip */
    k[5].w[1] = (uint32_t)((1u << 14) | (prim << 15)) | (3u << 28);
    k[5].w[2] = 0x512u;   /* ST, RGBAQ, XYZ2 */
    k[5].w[3] = 0;
    setv(&k[6], (float)g_ox0 + 16.0f * v->cx, (float)g_oy0 + 16.0f * v->cy, v->za + (float)m->zbias, 0.0f);
    setv(&k[7], 1.0f / (16.0f * v->guard_px), 1.0f / (16.0f * v->guard_px), 1.0f, 1.0f);
    setv(&k[8], -m->fade_b, m->fade_a, 2.0f * v->near_z, 0.0f);
    k[9].w[0] = 0x0022u;   /* reject: MAC flags Sz (back-facing) or Zz (degenerate / padding) of the screen-space cross z */
    k[9].w[1] = m->fade_a != 1.0f || m->fade_b != 0.0f;   /* v2 only: work out the distance fade */
    k[9].w[2] = k[9].w[3] = 0;

    const uint64_t state[6] = { m->tex0, m->tex1, m->clamp, m->test, m->alpha, m->miptbp1 };
    if (g_skip_same && g_have_state && !memcmp(state, g_last_state, sizeof state)) {
        /* The GS is already set up: only the microprogram has to be done before its constants change, not the drawing. */
        push(DMATAG(0, DMA_ID_CNT, 0), VIF_FLUSHE, VIF_NOP);
    } else {
        push(DMATAG(0, DMA_ID_CNT, 0), VIF_FLUSH, VIF_NOP);   /* previous batch fully drawn before state changes */
        push(DMATAG(7, DMA_ID_REF, blk), VIF_NOP, VIF_DIRECT(7));
        memcpy(g_last_state, state, sizeof state);
        g_have_state = 1;
    }
    push(DMATAG(10, DMA_ID_REF, &blk[7]), VIF_STCYCL(1, 1), VIF_UNPACK(VIF_FMT_V4_32, 10, CONST_ADDR, 0, 0));

    const size_t at = (size_t)g_first[bi] * (g_strips ? 1u : 3u);
    const uint8_t *pp = g_pos + at * 8, *pu = g_uv + at * 4, *pc = g_col + at * 4;
    for (uint32_t done = 0; done < ntri; done += per_run) {
        const uint32_t t = ntri - done < per_run ? ntri - done : per_run;   /* multiple of 4 */
        const uint32_t nv = g_strips ? t : 3u * t;
        push(DMATAG(0, DMA_ID_CNT, 0), VIF_STCYCL(1, 1), 0x04000000u | t);                         /* ITOP t */
        push(DMATAG(nv / 2, DMA_ID_REF, pp), VIF_NOP, VIF_UNPACK(VIF_FMT_V4_16, nv, 0, 1, 1));
        push(DMATAG(nv / 4, DMA_ID_REF, pu), VIF_NOP, VIF_UNPACK(VIF_FMT_V2_16, nv, 72, 1, 0));
        push(DMATAG(nv / 4, DMA_ID_REF, pc), VIF_NOP, VIF_UNPACK(VIF_FMT_V4_8, nv, 144, 1, 1));
        push(DMATAG(0, DMA_ID_CNT, 0), VIF_MSCAL(0), VIF_NOP);
        pp += nv * 8; pu += nv * 4; pc += nv * 4;
        g_pend_chunks++;
    }
    g_pend_tris += g_strips ? b->n_indices / 3u : ntri;
    g_pend_batches++;
    return 1;
}

unsigned vu1w_submit(void)
{
    if (g_pend_batches == 0) {
        g_ntags = g_start;
        return 0;
    }
    push(DMATAG(0, DMA_ID_END, 0), VIF_FLUSHE, VIF_NOP);
    vu1_kick(g_tags + g_start);
    g_stat_tris += g_pend_tris;
    g_stat_chunks += g_pend_chunks;
    g_stat_batches += g_pend_batches;
    unsigned n = g_pend_tris;
    g_start = g_ntags;
    g_pend_tris = g_pend_chunks = g_pend_batches = 0;
    return n;
}
