/* CoD4PS2 - VU1 world renderer, EE side. See vu1_world.vsm for the microprogram and docs/PERFORMANCE.md for measurements.
 * SPDX-License-Identifier: GPL-3.0-only */
#include "core/look.h"
#include "renderer/vu1_world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gsInline.h>

#include "debug/perf.h"
#include "renderer/strip.h"
#include "renderer/clip_groups.h"
#include "renderer/vu1.h"
#include "renderer/vif_pack.h"
#include "renderer/vu1_world_code.h"
#include "renderer/vu1_world_fast_code.h"
#include "renderer/vu1_world_strip_code.h"
#include "renderer/vu1_world_pipe_code.h"
#include "renderer/vu1_world_pipe2_code.h"
#include "renderer/vu1_world_pipe3_code.h"

#define VU_LIGHT_GAIN 1.8f      /* the converter has no lightmaps yet: textures alone look dark next to the original, so brighten the static light */
#define T_MAX 24u                /* triangles per VU run (fills one half of the double buffer) */
#define BUF_OFFSET 433           /* qwords per buffer: 72 pos + 72 uv + 72 col + 1 tag + 9 * 24 output + 0 spare */
#define CONST_ADDR 900u
#define MAX_BATCHES_PER_CHAIN 1400u
#define BLK_QW 17u   /* per batch: 7 QW of GS state (tag + 6 registers) + 10 QW of VU constants */
#define TAG_CAP 32000u          /* 500 KiB. A heavy view writes about 20,000 a frame: smaller and vu1w_begin waits for VU1 mid-frame */

/* A/B option until the TTE packet layout has also passed console testing. */
#ifdef COD4PS2_COMPACT_TAGS
#define TAGS_PER_RUN 4u
#else
#define TAGS_PER_RUN 5u
#endif

typedef struct __attribute__((aligned(16))) { uint32_t w[4]; } QW;

/* Keep two doubleword stores. The historical hand-written sq path stalled VIF1. */
static inline void sq2(void *dst, uint64_t lo, uint64_t hi)
{
    ((volatile uint64_t *)dst)[0] = lo;
    ((volatile uint64_t *)dst)[1] = hi;
}
static inline uint32_t fbits(float f) { union { float f; uint32_t u; } x; x.f = f; return x.u; }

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
static uint32_t g_last_same;               /* Vu1Mat.same of the previous batch */
typedef struct { uint64_t w[5]; } RunKey;   /* what 905..909 depend on besides the GS state: prim, zbias | fade_a, fade_b | cx, cy | za | guard_px | near_z */
static RunKey g_last_key;
static int g_have_state;
static int g_pipe_code = 2;                /* strips with a throughput-scheduled program (default 2): 0 = vu1_world_strip.vsm, 1 = vu1_world_pipe.vsm, 2 = vu1_world_pipe2.vsm, 3 = vu1_world_pipe3.vsm */
static int g_fast_code;                    /* the paired microprogram (vu1_world_fast.vsm) */
static unsigned g_ntags, g_nblk, g_stat_tris, g_stat_chunks, g_stat_batches, g_pend_tris, g_pend_chunks, g_pend_batches;

static unsigned g_cl_culled, g_cl_seen;
#ifdef COD4PS2_DEV
static WorldTraffic g_traffic;
static unsigned g_payload, g_vertices, g_states;
const WorldTraffic *vu1w_traffic(void) { return &g_traffic; }
#endif

void vu1w_stats_reset(void)
{
    g_stat_tris = g_stat_chunks = g_stat_batches = 0;
    g_cl_culled = g_cl_seen = 0;
#ifdef COD4PS2_DEV
    memset(&g_traffic, 0, sizeof g_traffic);
#endif
}
unsigned vu1w_stat_tris(void) { return g_stat_tris; }
unsigned vu1w_stat_chunks(void) { return g_stat_chunks; }
unsigned vu1w_stat_batches(void) { return g_stat_batches; }
unsigned vu1w_stat_clusters_culled(void) { return g_cl_culled; }
unsigned vu1w_stat_clusters_seen(void) { return g_cl_seen; }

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

/* ------------------------------------------------------------------ clusters
 * A world batch is cut into clusters of up to CL_TRIS triangles that face the same way (normals sorted into 54 directions, small
 * directions pooled into one "mixed" cluster). Each cluster is its own strip stream and chunk, with a bounding sphere and a back-face
 * cone, so a cluster that faces away from the eye or lies off the screen is not sent at all: the VU1 would only have thrown its
 * triangles away after transforming every vertex. Triangles are only reordered, positions are untouched. Blended batches (list order
 * matters) and the prop models stay one cluster that is always sent. */
#define CL_TRIS 32u
#define CL_MIN 8u
#define VU_WORLD_SCALE 0.0254f
/* Per cluster: its vertex and triangle counts (always kept), and, if there was room for it, the culling data (18 bytes): the bounding
 * sphere (centre in 0.05 m, radius in 0.01 m, rounded up; r = 0 means "always send") and the cone (axis in 1/32767, cos(alpha) in
 * 1/65535 rounded down, K in 1/32767 of the radius rounded up). Cluster strips are separate strips cut at the run ends, so their
 * vertex counts are what the draw loop needs even when the culling data is missing. */
typedef struct { int16_t c[3]; uint16_t r; int16_t a[3]; uint16_t cosa; int16_t k; } ClCull;
static ClCull *g_clc;              /* NULL: no culling data, the clusters are all sent */
static uint8_t *g_clnv, *g_clnt;
static uint16_t *g_ctri;           /* per clustered batch: its triangle numbers in cluster order (a cluster's are consecutive); NULL: not kept */
static uint32_t *g_cbase;          /* first g_ctri entry for clustered batches, first g_clip_groups box of a plain one */
/* Exact boxes for the EE's clip path: one per cluster (indexed like g_clnv), then one per CLIP_GROUP_TRIS triangles of each plain batch. */
static ClipGroup *g_clip_groups;
#define EE_LIST_CAP 3072u
static uint16_t g_ee_list[EE_LIST_CAP];   /* the triangles of the last batch added that the EE has to look at (clusters that may cross the near limit or the guard band) */
static uint32_t *g_bcl;            /* per batch: index of its first cluster (n_batches + 1 entries) */
static uint8_t *g_keep;            /* scratch: which clusters of the batch in hand are sent */
static unsigned g_max_cl;
static int g_cl_on = 1;
void vu1w_set_cluster_cull(int on) { g_cl_on = on != 0; }
int vu1w_cluster_cull(void) { return g_cl_on; }

static void tri_pos(const RmsBatch *b, const float ext[3], const RmsVert *bv, const uint16_t *ix, unsigned t, float p[3][3])
{
    for (int j = 0; j < 3; j++) {
        const RmsVert *q = &bv[ix[3 * t + j]];
        const float w0 = b->mins[0] + q->p[0] * ext[0], w1 = b->mins[1] + q->p[1] * ext[1], w2 = b->mins[2] + q->p[2] * ext[2];
        p[j][0] = w0 * VU_WORLD_SCALE; p[j][1] = w2 * VU_WORLD_SCALE; p[j][2] = w1 * VU_WORLD_SCALE;   /* scene axes: (x, z, y) */
    }
}

/* Unit normal of the triangle as listed (front-facing when n . (eye - p) > 0); 0 if it has no area. */
static int tri_normal(const float p[3][3], float n[3])
{
    const float e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
    const float e2[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
    n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    const float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len < 1e-9f) return 0;
    n[0] /= len; n[1] /= len; n[2] /= len;
    return 1;
}

static unsigned dir_key(const float n[3])
{
    const float an[3] = { fabsf(n[0]), fabsf(n[1]), fabsf(n[2]) };
    const unsigned d = an[0] >= an[1] && an[0] >= an[2] ? 0u : (an[1] >= an[2] ? 1u : 2u);
    const unsigned u = (d + 1u) % 3u, w = (d + 2u) % 3u;
    int cu = (int)((n[u] / an[d] + 1.0f) * 1.5f), cw = (int)((n[w] / an[d] + 1.0f) * 1.5f);
    cu = cu < 0 ? 0 : (cu > 2 ? 2 : cu);
    cw = cw < 0 ? 0 : (cw > 2 ? 2 : cw);
    return (2u * d + (n[d] < 0.0f ? 1u : 0u)) * 9u + (unsigned)cu * 3u + (unsigned)cw;
}

#define CL_MISC 54u
enum { CL_DROPPED = 0, CL_INSIDE, CL_CROSSES };   /* g_keep: not sent; sent and wholly drawn by the VU1; sent and may need the EE */
/* Position of a triangle along a Morton curve through its batch, so that a run of CL_TRIS triangles of one direction is also a
 * compact patch: its bounding sphere and clip box are only useful if they are small. Cells are cubes of the longest batch side. */
static struct { const RmsVert *bv; const uint16_t *ix; float scale[3]; } g_curve;
static uint32_t curve_code(uint32_t t)
{
    uint32_t code = 0;
    for (unsigned k = 0; k < 3; k++) {
        const uint32_t sum = (uint32_t)g_curve.bv[g_curve.ix[3 * t]].p[k] + g_curve.bv[g_curve.ix[3 * t + 1]].p[k] + g_curve.bv[g_curve.ix[3 * t + 2]].p[k];
        uint32_t v = (uint32_t)((float)sum * g_curve.scale[k]) & 1023u;
        v = (v | (v << 16)) & 0x030000FFu;   /* bits to every third position */
        v = (v | (v << 8)) & 0x0300F00Fu;
        v = (v | (v << 4)) & 0x030C30C3u;
        v = (v | (v << 2)) & 0x09249249u;
        code |= v << k;
    }
    return code;
}

static int curve_cmp(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b, cx = curve_code(x), cy = curve_code(y);
    if (cx != cy) return cx < cy ? -1 : 1;
    return (x > y) - (x < y);
}

/* Sorts the batch's triangles into groups (order = triangle numbers, gstart = group starts, gstart[ng] = nt). With order NULL only
 * the number of groups is worked out. */
static unsigned batch_groups(const Rms *r, const RmsBatch *b, uint8_t *key, uint32_t *order, uint32_t *gstart)
{
    const RmsVert *bv = r->verts + b->first_vert;
    const uint16_t *ix = r->indices + b->first_index;
    const unsigned nt = b->n_indices / 3u;
    float ext[3];
    for (int k = 0; k < 3; k++) ext[k] = (b->maxs[k] - b->mins[k]) * (1.0f / 65535.0f);
    unsigned cnt[CL_MISC + 1u] = { 0 };
    for (unsigned t = 0; t < nt; t++) {
        float p[3][3], n[3];
        key[t] = (uint8_t)(tri_normal((tri_pos(b, ext, bv, ix, t, p), p), n) ? dir_key(n) : CL_MISC);
        cnt[key[t]]++;
    }
    for (unsigned k = 0; k < CL_MISC; k++)
        if (cnt[k] < CL_MIN) { cnt[CL_MISC] += cnt[k]; cnt[k] = 0; }
    unsigned ng = 0;
    for (unsigned k = 0; k <= CL_MISC; k++) ng += (cnt[k] + CL_TRIS - 1u) / CL_TRIS;
    if (!order) return ng;
    unsigned at[CL_MISC + 1u], run = 0;
    for (unsigned k = 0; k <= CL_MISC; k++) { at[k] = run; run += cnt[k]; }
    for (unsigned t = 0; t < nt; t++) {
        const unsigned k = cnt[key[t]] ? key[t] : CL_MISC;
        key[t] = (uint8_t)k;   /* what the group is, for the cone */
        order[at[k]++] = t;
    }
    {
        float longest = 1e-6f;
        for (int k = 0; k < 3; k++) if (ext[k] > longest) longest = ext[k];
        g_curve.bv = bv; g_curve.ix = ix;
        for (int k = 0; k < 3; k++) g_curve.scale[k] = ext[k] / longest * (1023.0f / (3.0f * 65535.0f));
        for (unsigned k = 0, from = 0; k <= CL_MISC; from += cnt[k], k++)
            if (cnt[k] > CL_TRIS) qsort(order + from, cnt[k], sizeof order[0], curve_cmp);
    }
    unsigned g = 0, pos = 0;
    for (unsigned k = 0; k <= CL_MISC; k++)
        for (unsigned left = cnt[k]; left;) {
            const unsigned take = left < CL_TRIS ? left : CL_TRIS;
            gstart[g++] = pos;
            pos += take; left -= take;
        }
    gstart[g] = nt;
    return g;
}

/* The bounding sphere and back-face cone of triangles order[g0..g1), packed so that every rounding makes the test more cautious. */
static void cluster_bounds(const Rms *r, const RmsBatch *b, const uint32_t *order, unsigned g0, unsigned g1, int cone, ClCull *o)
{
    const RmsVert *bv = r->verts + b->first_vert;
    const uint16_t *ix = r->indices + b->first_index;
    float ext[3];
    for (int k = 0; k < 3; k++) ext[k] = (b->maxs[k] - b->mins[k]) * (1.0f / 65535.0f);
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f }, sum[3] = { 0, 0, 0 };
    for (unsigned i = g0; i < g1; i++) {
        float p[3][3], n[3];
        tri_pos(b, ext, bv, ix, order[i], p);
        for (int j = 0; j < 3; j++)
            for (int k = 0; k < 3; k++) { if (p[j][k] < lo[k]) lo[k] = p[j][k]; if (p[j][k] > hi[k]) hi[k] = p[j][k]; }
        if (tri_normal(p, n)) { sum[0] += n[0]; sum[1] += n[1]; sum[2] += n[2]; }
    }
    float c[3];
    for (int k = 0; k < 3; k++) {
        const float m = (lo[k] + hi[k]) * 0.5f * 20.0f;   /* 0.05 m steps */
        int q = (int)(m < 0 ? m - 0.5f : m + 0.5f);
        if (q > 32767) q = 32767;
        if (q < -32767) q = -32767;
        o->c[k] = (int16_t)q;
        c[k] = (float)q * 0.05f;
    }
    float r2 = 0.0f;
    for (unsigned i = g0; i < g1; i++) {
        float p[3][3];
        tri_pos(b, ext, bv, ix, order[i], p);
        for (int j = 0; j < 3; j++) {
            const float d0 = p[j][0] - c[0], d1 = p[j][1] - c[1], d2 = p[j][2] - c[2];
            const float d = d0 * d0 + d1 * d1 + d2 * d2;
            if (d > r2) r2 = d;
        }
    }
    const float rm = sqrtf(r2) + 0.01f;
    unsigned rq = (unsigned)(rm * 100.0f) + 1u;
    o->cosa = 0; o->k = 32767; o->a[0] = o->a[1] = o->a[2] = 0;
    if (rq > 65534u) { o->r = 0; return; }   /* too big for the packing: always sent */
    o->r = (uint16_t)rq;
    const float rr = (float)rq * 0.01f;
    const float l = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
    if (!cone || l < 1e-6f) return;
    int16_t aq[3];
    float a[3];
    for (int k = 0; k < 3; k++) { aq[k] = (int16_t)(int)(sum[k] / l * 32767.0f + (sum[k] < 0 ? -0.5f : 0.5f)); a[k] = (float)aq[k] * (1.0f / 32767.0f); }
    float mu = 2.0f, kk = -1e30f;
    for (unsigned i = g0; i < g1; i++) {
        float p[3][3], n[3];
        tri_pos(b, ext, bv, ix, order[i], p);
        if (!tri_normal(p, n)) continue;
        const float d = n[0] * a[0] + n[1] * a[1] + n[2] * a[2];
        if (d < mu) mu = d;
        const float g = n[0] * (c[0] - p[0][0]) + n[1] * (c[1] - p[0][1]) + n[2] * (c[2] - p[0][2]);
        if (g > kk) kk = g;
    }
    mu -= 1e-3f;   /* the axis is not exactly unit length, and cos(alpha) is rounded down */
    if (mu > 0.02f) {
        float kq = (kk + 0.005f) / rr * 32767.0f;
        if (kq > 32767.0f) kq = 32767.0f;
        if (kq < -32767.0f) kq = -32767.0f;
        o->a[0] = aq[0]; o->a[1] = aq[1]; o->a[2] = aq[2];
        o->cosa = (uint16_t)(mu * 65535.0f);
        o->k = (int16_t)(int)ceilf(kq);
    }
}

/* With unit normals n_i (front-facing when n_i . (eye - p_i) > 0), a = the mean direction, cos(alpha) = min n_i . a and
 * K = max n_i . (c - p_i): for w = eye - c every triangle has n_i . (eye - p_i) = n_i . w + n_i . (c - p_i)
 * <= |w| cos(max(0, angle(a, w) - alpha)) + K, which is not positive when cos(alpha) (a . w) + sin(alpha) sqrt(|w|^2 - (a . w)^2) + K <= 0:
 * then no triangle of the cluster faces the eye. */
static inline int cluster_back(const ClCull *c, float rr, float wx, float wy, float wz)
{
    const float cosa = (float)c->cosa * (1.0f / 65535.0f), k = (float)c->k * rr * (1.0f / 32767.0f);
    const float aw = ((float)c->a[0] * wx + (float)c->a[1] * wy + (float)c->a[2] * wz) * (1.0f / 32767.0f);
    if (cosa * aw + k > 0.0f) return 0;
    float t = wx * wx + wy * wy + wz * wz - aw * aw;
    if (t < 0.0f) t = 0.0f;
    /* sin(alpha) sqrt(t) <= -(cosa aw + k), whose right side is not negative here: squared, neither root is needed. */
    const float m = cosa * aw + k;
    return (1.0f - cosa * cosa) * t <= m * m;
}

/* A batch with no cluster list keeps its triangle order and is boxed in groups of CLIP_GROUP_TRIS. */
static inline int plain_batch(uint32_t bi) { return g_bcl[bi + 1] == g_bcl[bi]; }
static inline unsigned group_min(const Rms *r, uint32_t bi) { return bi < r->n_world_batches ? CLIP_GROUP_MIN_WORLD : CLIP_GROUP_MIN; }

static void box_tris(ClipGroup *g, const RmsVert *bv, const uint16_t *ix, const uint16_t *tris, unsigned first, unsigned n)
{
    *g = (ClipGroup){ {65535,65535,65535}, {0,0,0} };
    for (unsigned k = 0; k < n; k++) {
        const unsigned t = tris ? tris[k] : first + k;
        for (unsigned j = 0; j < 3; j++) clip_group_extend(g, bv[ix[3u * t + j]].p);
    }
}

/* After strip scratch is dead, use spare map space for the EE-only clip boxes. A plain batch has no cluster list, so its
 * g_cbase slot is free. Without room the EE looks at every triangle of the flagged clusters, or at the whole plain batch. */
static void clip_groups_init(Arena *arena, const Rms *r)
{
    if (!g_strips || !g_cbase) return;
    const uint32_t ncl = g_bcl[r->n_batches];
    size_t count = ncl;
    for (uint32_t i = 0; i < r->n_batches; i++) {
        const unsigned nt = r->batches[i].n_indices / 3u;
        if (!plain_batch(i) || nt < group_min(r, i)) continue;
        g_cbase[i] = (uint32_t)count;
        count += (nt + CLIP_GROUP_TRIS - 1u) / CLIP_GROUP_TRIS;
    }
    if (!count || count * sizeof(*g_clip_groups) + 16u > arena->size - arena->used) return;
    g_clip_groups = arena_alloc(arena, count * sizeof(*g_clip_groups), 16);
    if (!g_clip_groups) return;
    for (uint32_t i = 0; i < r->n_batches; i++) {
        const RmsBatch *b = &r->batches[i];
        const unsigned nt = b->n_indices / 3u;
        const RmsVert *bv = r->verts + b->first_vert;
        const uint16_t *ix = r->indices + b->first_index;
        if (!plain_batch(i)) {
            const uint16_t *tris = g_ctri + g_cbase[i];
            for (uint32_t k = g_bcl[i]; k < g_bcl[i + 1]; k++) {
                box_tris(&g_clip_groups[k], bv, ix, tris, 0, g_clnt[k]);
                tris += g_clnt[k];
            }
        } else if (nt >= group_min(r, i)) {
            ClipGroup *g = g_clip_groups + g_cbase[i];
            for (unsigned first = 0; first < nt; first += CLIP_GROUP_TRIS, g++)
                box_tris(g, bv, ix, NULL, first, first + CLIP_GROUP_TRIS < nt ? CLIP_GROUP_TRIS : nt - first);
        }
    }
    printf("vu1w: %u clip boxes, %u bytes\n", (unsigned)count, (unsigned)(count * sizeof(*g_clip_groups)));
}

/* The triangles the EE has to look at, or NULL for the whole batch. For a clustered batch this must follow its vu1w_add_batch,
 * which marked in g_keep the clusters that may cross the near limit or the guard band; their boxes are tested here with the
 * same matrix the EE transforms with, so only clusters that really hold a rejected, visible corner are listed. */
const uint16_t *vu1w_clip_tris(const Rms *r, uint32_t bi, const float m[3][3], const float t[3],
                               float lx, float ly, float gx, float gy, float near_z, unsigned *n)
{
    if (!g_strips || !g_cbase) return NULL;
    const unsigned nt = r->batches[bi].n_indices / 3u;
    unsigned used = 0;
    if (!plain_batch(bi)) {
        if (!g_ctri) return NULL;
        const uint16_t *tris = g_ctri + g_cbase[bi];
        for (uint32_t k = g_bcl[bi], at = 0; k < g_bcl[bi + 1]; k++, at++) {
            const unsigned count = g_clnt[k];
            if (g_keep[at] == CL_CROSSES && (!g_clip_groups || clip_group_needed(&g_clip_groups[k], m, t, lx, ly, gx, gy, near_z))) {
                if (used + count > EE_LIST_CAP) return NULL;
                for (unsigned j = 0; j < count; j++) g_ee_list[used++] = tris[j];
            }
            tris += count;
        }
    } else {
        if (!g_clip_groups || nt < group_min(r, bi)) return NULL;
        const ClipGroup *g = g_clip_groups + g_cbase[bi];
        for (unsigned first = 0; first < nt; first += CLIP_GROUP_TRIS, g++) {
            if (!clip_group_needed(g, m, t, lx, ly, gx, gy, near_z)) continue;
            const unsigned end = first + CLIP_GROUP_TRIS < nt ? first + CLIP_GROUP_TRIS : nt;
            if (used + (end - first) > EE_LIST_CAP) return NULL;
            for (unsigned j = first; j < end; j++) g_ee_list[used++] = (uint16_t)j;
        }
        if (used == nt) return NULL;
    }
#ifdef COD4PS2_DEV
    g_traffic.clip_saved += nt - used;
#endif
    *n = used;
    return g_ee_list;
}

int vu1w_init(GSGLOBAL *gs, Arena *perm, const Rms *r)
{
    /* A new map can fail the optional culling allocation. Never reuse the
     * previous arena's pointer or size the new scratch from its batches. */
    g_clc = NULL; g_max_cl = 0; g_clip_groups = NULL;
    g_ctri = NULL; g_cbase = NULL;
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
    uint32_t *c_order = NULL, *c_gstart = NULL;
    uint8_t *c_key = NULL;
    ClCull *c_rec = NULL;
    uint32_t ncl = 0;
    if (g_strips) {
        /* Clusters: batch_groups only counts them first, so that their small tables and the strips' scratch can be sized. */
        uint32_t maxnt = 1;
        g_bcl = (uint32_t *)arena_alloc(perm, sizeof(uint32_t) * (g_n_batches + 1), 16);
        if (!g_bcl) return 0;
        uint8_t *count_key = NULL;
        for (uint32_t i = 0; i < g_n_batches; i++) { const unsigned nt = r->batches[i].n_indices / 3u; if (nt > maxnt) maxnt = nt; }
        const size_t mark = arena_mark(perm);
        count_key = (uint8_t *)arena_alloc(perm, maxnt, 16);
        if (!count_key) return 0;
        size_t bound = 0;
        for (uint32_t i = 0; i < g_n_batches; i++) {
            const RmsBatch *b = &r->batches[i];
            g_bcl[i] = ncl;
            const int plain = i >= r->n_world_batches || keeps_order(r, b) || b->n_indices / 3u <= 1u;
            const unsigned ng = plain ? 0u : batch_groups(r, b, count_key, NULL, NULL);
            if (ng > g_max_cl) g_max_cl = ng;
            ncl += ng;
            bound += b->n_indices + 3u * ng + 8u;   /* every triangle on its own, plus each cluster's padding */
        }
        g_bcl[g_n_batches] = ncl;
        arena_reset_to(perm, mark);
        g_clnv = (uint8_t *)arena_alloc(perm, ncl ? ncl : 1, 16);
        g_clnt = (uint8_t *)arena_alloc(perm, ncl ? ncl : 1, 16);
        g_keep = (uint8_t *)arena_alloc(perm, g_max_cl ? g_max_cl : 1, 16);
        if (!g_clnv || !g_clnt || !g_keep) return 0;
        if (maxnt < 65536u) {   /* the triangle lists that let the EE clip only the clusters that need it; without them it clips whole batches */
            size_t ct = 0;
            for (uint32_t i = 0; i < g_n_batches; i++) if (g_bcl[i + 1] != g_bcl[i]) ct += r->batches[i].n_indices / 3u;
            g_cbase = (uint32_t *)arena_alloc(perm, sizeof(uint32_t) * (g_n_batches + 1), 16);
            g_ctri = g_cbase ? (uint16_t *)arena_alloc(perm, sizeof(uint16_t) * (ct ? ct : 1), 16) : NULL;
            if (!g_ctri) g_cbase = NULL;
        }
        size_t need = bound * 3u + (size_t)maxnt * 9u + 8u + sizeof(ClCull) * (size_t)ncl + 128u;
        need = (need + 63u) & ~(size_t)63u;
        if (need + 64u > perm->size - perm->used) g_strips = 0;
        else {
            uint8_t *end = (uint8_t *)(((uintptr_t)perm->base + perm->size - need) & ~(uintptr_t)15u);
            s_vert = (uint16_t *)(void *)end;
            s_flag = end + bound * 2u;
            c_key = s_flag + bound;
            c_order = (uint32_t *)(void *)(((uintptr_t)(c_key + maxnt) + 3u) & ~(uintptr_t)3u);
            c_gstart = c_order + maxnt;
            c_rec = (ClCull *)(void *)(((uintptr_t)(c_gstart + maxnt + 2u) + 3u) & ~(uintptr_t)3u);
        }
    }
    uint32_t total = 0, ctot = 0;
    for (uint32_t i = 0; i < g_n_batches; i++) {
        const RmsBatch *b = &r->batches[i];
        uint32_t t = b->n_indices / 3;
        g_first[i] = total;
        if (g_cbase) g_cbase[i] = ctot;
        if (g_strips) {
            const int plain = i >= r->n_world_batches || keeps_order(r, b) || t <= 1u;
            if (plain) {
                g_tris[i] = strip_build(r->indices + b->first_index, t, keeps_order(r, b), s_vert + total, s_flag + total);
            } else {
                const unsigned ng = batch_groups(r, b, c_key, c_order, c_gstart);
                unsigned off = 0;
                for (unsigned g = 0; g < ng; g++) {
                    uint16_t tmp[3u * CL_TRIS];
                    const unsigned n = c_gstart[g + 1] - c_gstart[g];
                    for (unsigned k = 0; k < n; k++)
                        for (unsigned j = 0; j < 3; j++) tmp[3u * k + j] = r->indices[b->first_index + 3u * c_order[c_gstart[g] + k] + j];
                    const unsigned nv = strip_build(tmp, n, 0, s_vert + total + off, s_flag + total + off);
                    cluster_bounds(r, b, c_order, c_gstart[g], c_gstart[g + 1], c_key[c_order[c_gstart[g]]] != CL_MISC, &c_rec[g_bcl[i] + g]);
                    g_clnv[g_bcl[i] + g] = (uint8_t)nv;
                    g_clnt[g_bcl[i] + g] = (uint8_t)n;
                    off += nv;
                }
                if (g_ctri) { for (unsigned p = 0; p < c_gstart[ng]; p++) g_ctri[ctot + p] = (uint16_t)c_order[p]; ctot += c_gstart[ng]; }
                g_tris[i] = off;
            }
        } else
            g_tris[i] = (t + 3u) & ~3u;
        total += g_tris[i];
    }
    if (g_cbase) g_cbase[g_n_batches] = ctot;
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
        {   /* the culling data stays only if it fits below the scratch it is copied from; the clusters are then drawn without it */
            const size_t bytes = sizeof(ClCull) * (size_t)ncl;
            if (ncl && perm->base + perm->used + bytes + 16u <= (uint8_t *)s_vert) {
                g_clc = (ClCull *)arena_alloc(perm, bytes, 16);
                if (g_clc) memcpy(g_clc, c_rec, bytes);
            }
            printf("vu1w: %u clusters in %u batches, culling data %s (%u KiB)\n", (unsigned)ncl, (unsigned)g_n_batches, g_clc ? "kept" : "dropped, no room", (unsigned)(bytes / 1024u));
        }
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
    clip_groups_init(perm, r);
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

static inline void put_tag(uint64_t tag, uint32_t v0, uint32_t v1)
{
    sq2(&g_tags_w[g_ntags++], tag, (uint64_t)v0 | ((uint64_t)v1 << 32));
}

static int push(uint64_t tag, uint32_t v0, uint32_t v1)
{
    if (g_ntags >= TAG_CAP)
        return 0;
    put_tag(tag, v0, v1);
    return 1;
}

void vu1w_set_skip_same(int on) { g_skip_same = on; }
void vu1w_set_fast(int on) { g_fast_code = on; }
void vu1w_set_pipe(int on) { g_pipe_code = on; }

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
    g_last_same = 0;
    g_pend_tris = g_pend_chunks = g_pend_batches = 0;
    const int pipe = g_strips && g_pipe_code;
    const int pipe2 = pipe && g_pipe_code == 2;
    const uint32_t *code;
    unsigned n_instr;
#define PROGRAM(a) do { code = a; n_instr = (unsigned)sizeof a / 8u; } while (0)
    if (pipe && g_pipe_code >= 3) PROGRAM(vu1_world_pipe3_code);
    else if (pipe2) PROGRAM(vu1_world_pipe2_code);
    else if (pipe) PROGRAM(vu1_world_pipe_code);
    else if (g_strips) PROGRAM(vu1_world_strip_code);
    else if (g_fast_code) PROGRAM(vu1_world_fast_code);
    else PROGRAM(vu1_world_code);
#undef PROGRAM
#ifdef COD4PS2_DEV
    g_payload = (n_instr + 1u) / 2u;
    g_vertices = g_states = 0;
#endif
    g_ntags += vu1_mpg_tags(&g_tags_w[g_ntags], code, n_instr);   /* 3 entries at most; vu1w_begin keeps an eighth of the list free */
    push(DMATAG(0, DMA_ID_CNT, 0), VIF_BASE(0), VIF_OFFSET(BUF_OFFSET));
    push(DMATAG(0, DMA_ID_CNT, 0), VIF_STCYCL(1, 1), VIF_NOP);
}

static inline void setv(QW *q, float x, float y, float z, float w)
{
    sq2(q, (uint64_t)fbits(x) | ((uint64_t)fbits(y) << 32), (uint64_t)fbits(z) | ((uint64_t)fbits(w) << 32));
}

/* Forced inline: it runs for every kept cluster, and a call spills the camera and both vectors to the stack. */
static inline __attribute__((always_inline)) void cam_of(const Vu1View *v, const float s[3], float out[3])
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

/* What the last vu1w_add_batch found: -1 unknown (no cluster data: use the box test), 0 every cluster it sent is inside the near limit and the
 * guard band, 1 some cluster may cross them. */
static int g_last_cross = -1;

/* 1 when the VU1 drew the whole of what it was given of the batch just added, so the EE has nothing to clip: the box test, or with cluster
 * data only the clusters that were really sent (a floor batch that runs behind the camera is mostly not sent). */
int vu1w_last_batch_safe(const Vu1View *v, const RmsBatch *b)
{
    return g_last_cross < 0 ? vu1w_batch_safe(v, b) : !g_last_cross;
}

static inline void adpair(QW *q, uint64_t data, uint32_t reg)
{
    sq2(q, data, (uint64_t)reg);
}

#define VU1_STATS 0   /* diagnostic: what share of the triangles sent to VU1 is drawn (EE-side counting, slow; PCSX2 only) */
#if VU1_STATS
static struct { double tris, back, off, vis, chunks, chunks_alive, batches, batches_alive; unsigned long printed; } g_vs;
static void vstats_batch(const Vu1View *v, const Rms *r, uint32_t bi)
{
    const RmsBatch *b = &r->batches[bi];
    const RmsVert *bv = r->verts + b->first_vert;
    const uint16_t *idx = r->indices + b->first_index;
    const unsigned nt = b->n_indices / 3u;
    const float S = v->world_scale;
    const float ext[3] = { (b->maxs[0] - b->mins[0]) * (1.0f / 65535.0f), (b->maxs[1] - b->mins[1]) * (1.0f / 65535.0f), (b->maxs[2] - b->mins[2]) * (1.0f / 65535.0f) };
    int batch_alive = 0, chunk_alive = 0;
    for (unsigned t = 0; t < nt; t++) {
        float x[3], y[3];
        int behind = 0;
        for (int k = 0; k < 3; k++) {
            const RmsVert *q = &bv[idx[3 * t + k]];
            const float sc[3] = { (b->mins[0] + q->p[0] * ext[0]) * S, (b->mins[2] + q->p[2] * ext[2]) * S, (b->mins[1] + q->p[1] * ext[1]) * S };
            float c[3];
            cam_of(v, sc, c);
            if (c[2] < v->near_z) { behind = 1; c[2] = v->near_z; }
            x[k] = v->cx + v->fx * c[0] / c[2];
            y[k] = v->cy - v->fy * c[1] / c[2];
        }
        int alive = 0;
        const float cz = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
        if (!behind && cz <= 0.0f) g_vs.back += 1.0;
        else if ((x[0] < 0 && x[1] < 0 && x[2] < 0) || (x[0] > 2 * v->cx && x[1] > 2 * v->cx && x[2] > 2 * v->cx) ||
                 (y[0] < 0 && y[1] < 0 && y[2] < 0) || (y[0] > 2 * v->cy && y[1] > 2 * v->cy && y[2] > 2 * v->cy)) g_vs.off += 1.0;
        else { g_vs.vis += 1.0; alive = 1; }
        g_vs.tris += 1.0;
        batch_alive |= alive;
        chunk_alive |= alive;
        if (t % 36u == 35u || t + 1u == nt) { g_vs.chunks += 1.0; g_vs.chunks_alive += chunk_alive; chunk_alive = 0; }
    }
    g_vs.batches += 1.0; g_vs.batches_alive += batch_alive;
    if (g_vs.tris > 4.0e6) {
        printf("vstats: of %.0f triangles sent to VU1: back-facing %.1f%%, off screen %.1f%%, drawn %.1f%%; batches with something drawn %.1f%% (%.0f), chunks of 36 triangles with something drawn %.1f%%" "\n",
               g_vs.tris, 100.0 * g_vs.back / g_vs.tris, 100.0 * g_vs.off / g_vs.tris, 100.0 * g_vs.vis / g_vs.tris,
               100.0 * g_vs.batches_alive / g_vs.batches, g_vs.batches, 100.0 * g_vs.chunks_alive / g_vs.chunks);
        memset(&g_vs, 0, sizeof g_vs);
    }
}
#endif

/* Runs of a cluster's strip, without a divide: its vertex count fits a byte. */
_Static_assert(255u <= 4u * STRIP_RUN, "cluster_runs handles at most four runs");
static inline unsigned cluster_runs(unsigned nv) { return (nv > 0u) + (nv > STRIP_RUN) + (nv > 2u * STRIP_RUN) + (nv > 3u * STRIP_RUN); }

#define TAG(tag_, v0_, v1_) sq2(tw++, (tag_), (uint64_t)(v0_) | ((uint64_t)(v1_) << 32))
/* Unrolling the three-axis setup loops is worth about 4% of list building (PCSX2); it does not reorder float arithmetic. */
__attribute__((optimize("O3", "unroll-loops")))
int vu1w_add_batch(const Vu1View *v, const Rms *r, uint32_t bi, const Vu1Mat *m)
{
    const RmsBatch *b = &r->batches[bi];
    const uint32_t ntri = g_tris[bi];
    g_last_cross = -1;
    if (ntri == 0)
        return 1;
#if VU1_STATS
    vstats_batch(v, r, bi);
#endif
    const uint32_t per_run = g_strips ? STRIP_RUN : T_MAX;   /* ntri counts vertices with strips */
    uint32_t chunks = (ntri + per_run - 1u) / per_run;
    uint32_t kept_tris = b->n_indices / 3u;
    unsigned ncl = 0;
    const uint8_t *clnv = NULL, *clnt = NULL;
    const ClCull *clc = NULL;
    if (g_strips && g_bcl[bi + 1] != g_bcl[bi]) {
        /* A batch of clusters: each is its own run(s). Not sent: those facing away from the eye, those wholly off the screen. */
        ncl = g_bcl[bi + 1] - g_bcl[bi];
        clnv = g_clnv + g_bcl[bi]; clnt = g_clnt + g_bcl[bi];
        clc = g_clc && g_cl_on ? g_clc + g_bcl[bi] : NULL;
        chunks = 0;
        kept_tris = 0;
        int cross = clc ? 0 : -1;
        /* Local copies: the byte stored per cluster below could alias anything reached through a pointer, so without them the
         * compiler reads the camera back from memory for every cluster. */
        const Vu1View view = *v;
        uint8_t *const keep_out = g_keep;
        for (unsigned k = 0; k < ncl; k++) {
            int keep = 1, ck = 0;
            if (clc && clc[k].r) {
                const float rr = (float)clc[k].r * 0.01f;
                const float c[3] = { (float)clc[k].c[0] * 0.05f, (float)clc[k].c[1] * 0.05f, (float)clc[k].c[2] * 0.05f };
                if (cluster_back(&clc[k], rr, view.pos[0] - c[0], view.pos[1] - c[1], view.pos[2] - c[2])) {
                    keep = 0;
                } else {
                    float cc[3];
                    cam_of(&view, c, cc);
                    /* For each opposing pair only the smaller signed distance can reject first. */
                    if (-fabsf(cc[0]) + view.tx * cc[2] < -rr * view.nx ||
                        -fabsf(cc[1]) + view.ty * cc[2] < -rr * view.ny ||
                        cc[2] + rr < view.near_z) keep = 0;
                    else {   /* sent: can any of it cross the near limit or the guard band (the box test of vu1w_batch_safe, per cluster)? */
                        const float rs = rr + 0.02f, zf = cc[2] - rs;
                        if (zf < view.near_z * 1.02f || (fabsf(cc[0]) + rs) * view.fx > view.guard_px * zf * 0.98f ||
                            (fabsf(cc[1]) + rs) * view.fy > view.guard_px * zf * 0.98f) cross = ck = 1;
#ifdef COD4PS2_DEV
                        if (ck) {
                            if (zf < view.near_z * 1.02f) g_traffic.near_tests++;
                            else g_traffic.side_tests++;
                            g_traffic.clip_tests += clnt[k];
                        }
#endif
                    }
                }
            } else if (clc) {   /* no bounds for this one: assume it may cross */
                cross = ck = 1;
#ifdef COD4PS2_DEV
                g_traffic.unbounded++;
#endif
            }
            keep_out[k] = (uint8_t)(!keep ? CL_DROPPED : ck || !clc ? CL_CROSSES : CL_INSIDE);
            if (keep) { chunks += cluster_runs(clnv[k]); kept_tris += clnt[k]; }
        }
        g_last_cross = cross;
        g_cl_seen += ncl;
        if (chunks == 0) g_cl_culled += ncl;
        if (chunks == 0) return 1;
    }
    if (g_nblk + BLK_QW > BLK_QW * MAX_BATCHES_PER_CHAIN || g_ntags + 4u + TAGS_PER_RUN * chunks + 1u > TAG_CAP)
        return 0;
    QW *blk = &g_blk_w[g_nblk];   /* written in address order, never read */

    /* What stays the same from one batch of a material run to the next is not written or sent again: the GS state (a DIRECT packet)
     * and the constants 905..909 (GIF tag, screen offset, guard band, fade). VU data memory keeps them until they are replaced, and
     * the chain restarts with have_state = 0. Only 900..904 (the batch's own axes, origin and UV scale) are sent for every batch.
     * Block layout: 0..4 batch constants; 5..11 GS state; 12..16 run constants (the last two only when sent). */
    const uint64_t prim = g_strips ? (m->prim & ~(uint64_t)7u) | 4u : m->prim;   /* 4 = triangle strip */
    /* The same material setup as the batch before: nothing to compare. */
    const int known = m->same && m->same == g_last_same && g_skip_same && g_have_state;
    g_last_same = m->same;
    uint64_t state[6];
    RunKey key;
    if (!known) {
        state[0] = m->tex0; state[1] = m->tex1; state[2] = m->clamp; state[3] = m->test; state[4] = m->alpha; state[5] = m->miptbp1;
        union { float f[2]; uint64_t u; } a, b2, c;
        a.f[0] = m->fade_a; a.f[1] = m->fade_b;
        b2.f[0] = v->cx; b2.f[1] = v->cy;
        c.f[0] = v->za; c.f[1] = v->guard_px;
        key.w[0] = prim; key.w[1] = (uint64_t)(uint32_t)m->zbias; key.w[2] = a.u; key.w[3] = b2.u; key.w[4] = c.u;
    }
    /* near_z is part of the key through the guard/fade constants; it changes with the view only, which also changes cx..guard_px
     * for the props' per-instance views, so it is folded in below. */
    if (!known) key.w[1] |= (uint64_t)fbits(v->near_z) << 32;
    DmaTag *tw = g_tags_w + g_ntags;
    const int state_same = known || (g_skip_same && g_have_state && ((state[0] ^ g_last_state[0]) | (state[1] ^ g_last_state[1]) | (state[2] ^ g_last_state[2]) |
                                                          (state[3] ^ g_last_state[3]) | (state[4] ^ g_last_state[4]) | (state[5] ^ g_last_state[5])) == 0);
    const int run_same = known || (state_same && ((key.w[0] ^ g_last_key.w[0]) | (key.w[1] ^ g_last_key.w[1]) | (key.w[2] ^ g_last_key.w[2]) |
                                        (key.w[3] ^ g_last_key.w[3]) | (key.w[4] ^ g_last_key.w[4])) == 0);
    g_nblk += run_same ? 5u : BLK_QW;
#ifdef COD4PS2_DEV
    g_states += !state_same;
    g_payload += 5u + (run_same ? 0u : 5u) + (state_same ? 0u : 7u);
#endif

    const float S = v->world_scale;
    float ext[3];
    for (int i = 0; i < 3; i++) ext[i] = (b->maxs[i] - b->mins[i]) * (1.0f / 65535.0f);
    /* Batch-local integer axes (px, py, pz) in CoD4 world map to scene axes (0, 2, 1). */
    const int axis[3] = { 0, 2, 1 };
    const float *basis[3] = { v->right, v->up, v->fwd };   /* camera x, y, z rows of the rotation */
    const float fx16 = 16.0f * v->fx, fy16 = -16.0f * v->fy;   /* (16 * fx) * cx as before: same rounding */
    for (int c = 0; c < 3; c++) {
        const int sa = axis[c];
        const float f = S * ext[c];
        const float cx = basis[0][sa] * f, cy = basis[1][sa] * f, cz = basis[2][sa] * f;
        setv(&blk[c], fx16 * cx, fy16 * cy, 0.0f, cz);
    }
    {
        float o[3] = { b->mins[0] * S, b->mins[2] * S, b->mins[1] * S }, c0[3];
        cam_of(v, o, c0);
        setv(&blk[3], fx16 * c0[0], fy16 * c0[1], v->zb, c0[2]);
    }
    setv(&blk[4], b->uv_scale[0], b->uv_scale[1], 1.5f, 0.0f);   /* z: the strip program's winding factor */

    if (!state_same) {
        /* GS state: TEX0, TEX1, MIPTBP1, CLAMP, TEST, ALPHA as one A+D packet (tag + 6 registers). */
        sq2(&blk[5], (uint64_t)(6u | 0x8000u) | ((uint64_t)(1u << 28) << 32), 0xEu);
        adpair(&blk[6], m->tex0, 0x06);
        adpair(&blk[7], m->tex1, 0x14);
        adpair(&blk[8], m->clamp, 0x08);
        adpair(&blk[9], m->test, 0x47);
        adpair(&blk[10], m->alpha, 0x42);
        adpair(&blk[11], m->miptbp1, 0x34);
        for (int q = 0; q < 6; q++) g_last_state[q] = state[q];
    }
    if (!run_same) {
        QW *k = &blk[12];   /* constants 905..909 */
        sq2(&k[0], (uint64_t)((uint32_t)((1u << 14) | (prim << 15)) | (3u << 28)) << 32, 0x512u);   /* GIF tag: ST, RGBAQ, XYZ2 */
        setv(&k[1], (float)g_ox0 + 16.0f * v->cx, (float)g_oy0 + 16.0f * v->cy, v->za + (float)m->zbias, 0.0f);
        setv(&k[2], 1.0f / (16.0f * v->guard_px), 1.0f / (16.0f * v->guard_px), 1.0f, 1.0f);
        setv(&k[3], -m->fade_b, m->fade_a, 2.0f * v->near_z, 0.0f);
        /* reject mask 0x22: MAC flags Sz (back-facing) or Zz (degenerate / padding) of the screen-space cross z; then the v2-only
         * "work out the distance fade" word */
        sq2(&k[4], 0x0022u | ((uint64_t)(m->fade_a != 1.0f || m->fade_b != 0.0f) << 32), 0);
        g_last_key = key;
    }
    g_have_state = 1;

    if (state_same) {
        /* The GS is already set up: only the microprogram has to be done before its constants change, not the drawing. */
        TAG(DMATAG(0, DMA_ID_CNT, 0), VIF_FLUSHE, VIF_NOP);
    } else {
        TAG(DMATAG(0, DMA_ID_CNT, 0), VIF_FLUSH, VIF_NOP);   /* previous batch fully drawn before state changes */
        TAG(DMATAG(7, DMA_ID_REF, &blk[5]), VIF_NOP, VIF_DIRECT(7));
    }
    if (!run_same)
        TAG(DMATAG(5, DMA_ID_REF, &blk[12]), VIF_STCYCL(1, 1), VIF_UNPACK(VIF_FMT_V4_32, 5, CONST_ADDR + 5, 0, 0));
    TAG(DMATAG(5, DMA_ID_REF, &blk[0]), VIF_STCYCL(1, 1), VIF_UNPACK(VIF_FMT_V4_32, 5, CONST_ADDR, 0, 0));

    const size_t at = (size_t)g_first[bi] * (g_strips ? 1u : 3u);
    const uint8_t *pp0 = g_pos + at * 8, *pu0 = g_uv + at * 4, *pc0 = g_col + at * 4;
    uint32_t cl_at = 0, run_from = 0, run_count = 0;   /* vertices waiting to be sent, contiguous in the streams */
    const unsigned n_parts = ncl ? ncl : 1u;
    for (unsigned k = 0; k <= n_parts; k++) {
        uint32_t from = 0, count = 0;
        if (k < n_parts) {
            from = ncl ? cl_at : 0u; count = ncl ? clnv[k] : ntri;
            cl_at += ncl ? clnv[k] : 0u;
            if (ncl && !g_keep[k]) { g_cl_culled++; continue; }
            /* Neighbouring clusters that fit one run together share it. Each strip starts with its own two skipped corners and
             * the winding is stored per vertex, so the triangles drawn and their order are the same; the counts are multiples
             * of four, as VIF unpacking needs. */
            if (g_strips && run_count && run_from + run_count == from && run_count + count <= STRIP_RUN) { run_count += count; continue; }
        }
        if (run_count) {
            const uint8_t *pp = pp0 + (size_t)run_from * 8, *pu = pu0 + (size_t)run_from * 4, *pc = pc0 + (size_t)run_from * 4;
            for (uint32_t done = 0; done < run_count; done += per_run) {
                const uint32_t t = run_count - done < per_run ? run_count - done : per_run;   /* multiple of 4 */
                const uint32_t nv = g_strips ? t : 3u * t;
                /* Every batch's 900..904 UNPACK sets CYCLE to 1:1. No command in this
                 * loop changes it. TTE delivers both words before the position payload.
                 * ITOP counts vertices for strips and triangles for lists. */
#ifndef COD4PS2_COMPACT_TAGS
                vif_pack_run((volatile uint64_t *)tw, t, nv, (uint32_t)(uintptr_t)pp,
                             (uint32_t)(uintptr_t)pu, (uint32_t)(uintptr_t)pc);
                tw += 5;
#else
                const uint32_t first = VIF_ITOP(t);
                TAG(DMATAG(nv / 2, DMA_ID_REF, pp), first, VIF_UNPACK(VIF_FMT_V4_16, nv, 0, 1, 1));
                TAG(DMATAG(nv / 4, DMA_ID_REF, pu), VIF_NOP, VIF_UNPACK(VIF_FMT_V2_16, nv, 72, 1, 0));
                TAG(DMATAG(nv / 4, DMA_ID_REF, pc), VIF_NOP, VIF_UNPACK(VIF_FMT_V4_8, nv, 144, 1, 1));
                TAG(DMATAG(0, DMA_ID_CNT, 0), VIF_MSCAL(0), VIF_NOP);
#endif
                pp += nv * 8; pu += nv * 4; pc += nv * 4;
#ifdef COD4PS2_DEV
                g_vertices += nv;
#endif
                g_pend_chunks++;
            }
        }
        run_from = from; run_count = count;
    }
    g_ntags = (unsigned)(tw - g_tags_w);
    g_pend_tris += g_strips ? kept_tris : ntri;
    g_pend_batches++;
    return 1;
}

unsigned vu1w_pending_tags(void) { return g_pend_batches ? g_ntags - g_start : 0u; }

unsigned vu1w_submit(void)
{
    if (g_pend_batches == 0) {
        g_ntags = g_start;
        return 0;
    }
    push(DMATAG(0, DMA_ID_END, 0), VIF_FLUSHE, VIF_NOP);
    vu1_kick(g_tags + g_start);
#ifdef COD4PS2_DEV
    if (!vu1_fault()) {
        g_traffic.chains++;
        g_traffic.tags += g_ntags - g_start;
        g_traffic.states += g_states;
        g_traffic.vertices += g_vertices;
        g_traffic.payload += g_payload + g_vertices;   /* 8 + 4 + 4 bytes per padded vertex */
        if (g_ntags > g_traffic.peak_tags) g_traffic.peak_tags = g_ntags;
        if (g_nblk > g_traffic.peak_blocks) g_traffic.peak_blocks = g_nblk;
    }
#endif
    g_stat_tris += g_pend_tris;
    g_stat_chunks += g_pend_chunks;
    g_stat_batches += g_pend_batches;
    unsigned n = g_pend_tris;
    g_start = g_ntags;
    g_pend_tris = g_pend_chunks = g_pend_batches = 0;
    return n;
}
