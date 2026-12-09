/* SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/players.h"
#include "renderer/fx.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gsInline.h>

#include "core/common.h"
#include "debug/perf.h"
#include "filesystem/fs.h"
#include "platform/gfx.h"

#define PL_FILE_MAX KIB(1024)
#define PL_MODELS 6u            /* allies, axis; the same two coarser; the same two at a middle detail (a 4-model file has no middle) */
#define PL_MID 3.0f             /* metres: the middle body from here, the detailed one only closer */
#define PL_FAR 7.0f             /* metres (at the unzoomed field of view) beyond which the coarse body is used */
#define PL_MAX_VERTS 3500u
#define PL_MAX_MATS 4u
#define PL_FRAMES 20u
#define PL_VRAM KIB(128)
#define PL_STQ 300u            /* vertices per gsKit list call (a multiple of 3) */
#define PL_TRI_BUDGET 5000u    /* per frame: the gsKit one-shot queue is shared with the rest of the frame */
#define PL_MAX_DRAW 24u
#define PL_UNIT 0.0254f        /* CoD4 inches -> the scene's metres */

typedef struct { float u, v; uint8_t light, pad[3]; } PlVert;
typedef struct { uint16_t tex_w, tex_h, first_tri, tri_count; uint32_t tex_off; } PlMat;
/* g starts at 16 and the whole is 64 bytes, so the VU0 path can write its three data words with plain aligned stores (the gsKit types are packed). */
typedef struct { float sx, sy; uint32_t out, pad; GSPRIMSTQPOINT g; } __attribute__((aligned(16))) PlScreen;
_Static_assert(offsetof(PlScreen, g) == 16 && sizeof(PlScreen) == 64, "PlScreen layout");
enum { OUT_NEAR = 1, OUT_LEFT = 2, OUT_RIGHT = 4, OUT_ABOVE = 8, OUT_BELOW = 16, OUT_WILD = 32 };

typedef struct {
    unsigned nv, nt, nm;
    const PlMat *mat;
    const PlVert *vert;
    const uint16_t *idx;
    const uint32_t *frames;
    const float *uvq;   /* per vertex (u, v, 1, 0), 16-byte aligned, for the VU0 path; NULL when it did not fit */
    GSTEXTURE tex[PL_MAX_MATS];
} PlModel;

#define PL_UVQ_MAX 9200u
static float g_uvq[4u * PL_UVQ_MAX] __attribute__((aligned(16)));
static unsigned g_uvq_used;
static int g_pl_vu0;   /* the body vertices are transformed on VU0 (on from boot; SELECT+LEFT with a timing overlay up flips it) */
void players_set_vu0(int on) { g_pl_vu0 = on; }
static int g_pl_mid = 1;
void players_set_mid(int on) { g_pl_mid = on; }   /* test: 0 draws the detailed body out to 7 m as before the middle level */
static unsigned g_nmodels = 4u;
static uint8_t *g_file;
static PlScreen *g_scr;
static GSPRIMSTQPOINT g_list[PL_STQ] __attribute__((aligned(16)));
static uint32_t g_vram;
static PlModel g_model[PL_MODELS];
static int g_loaded;

int players_init(GSGLOBAL *gs, Arena *perm)
{
    g_file = (uint8_t *)arena_alloc(perm, PL_FILE_MAX + 64, 64);
    g_scr = (PlScreen *)arena_alloc(perm, sizeof(PlScreen) * PL_MAX_VERTS, 16);
    if (g_scr)
        for (unsigned i = 0; i < PL_MAX_VERTS; i++) { g_scr[i].g.rgbaq.tag = GS_RGBAQ; g_scr[i].g.stq.tag = GS_ST; g_scr[i].g.xyz2.tag = GS_XYZ2; }   /* never change: the VU0 path leaves them alone */
    g_vram = gsKit_vram_alloc(gs, PL_VRAM, GSKIT_ALLOC_USERBUFFER);
    return g_file && g_scr && g_vram != GSKIT_ALLOC_ERROR;
}

static int within(size_t size, uint32_t off, size_t len, unsigned align)
{
    return (off & (align - 1u)) == 0 && off <= size && len <= size - off;
}

/* Checks every count, offset and index of the file before anything is drawn from it. */
static int parse(long size)
{
    const uint8_t *f = g_file;
    uint16_t h[2];
    uint32_t total;
    g_uvq_used = 0;
    if (size < 16 + 4L * 24 || memcmp(f, "PLM2", 4) != 0) return 0;
    memcpy(h, f + 4, sizeof h);
    memcpy(&total, f + 8, sizeof total);
    if ((h[0] != 4u && h[0] != PL_MODELS) || h[1] != PL_FRAMES || total != (uint32_t)size || size < 16 + (long)h[0] * 24) return 0;
    g_nmodels = h[0];
    for (unsigned k = 0; k < g_nmodels; k++) {
        PlModel *m = &g_model[k];
        uint16_t c[4];
        uint32_t o[4];
        memcpy(c, f + 16 + 24 * k, sizeof c);
        memcpy(o, f + 16 + 24 * k + 8, sizeof o);
        m->nv = c[0]; m->nt = c[1]; m->nm = c[2];
        if (!m->nv || m->nv > PL_MAX_VERTS || !m->nm || m->nm > PL_MAX_MATS) return 0;
        if (!within((size_t)size, o[0], sizeof(PlMat) * m->nm, 4) || !within((size_t)size, o[1], sizeof(PlVert) * m->nv, 4)
            || !within((size_t)size, o[2], 6u * (size_t)m->nt, 2) || !within((size_t)size, o[3], 4u * (size_t)PL_FRAMES * (m->nv + 1u), 4)) return 0;
        m->mat = (const PlMat *)(f + o[0]);
        m->vert = (const PlVert *)(f + o[1]);
        m->idx = (const uint16_t *)(f + o[2]);
        m->frames = (const uint32_t *)(f + o[3]);
        m->uvq = NULL;
        if (g_uvq_used + m->nv <= PL_UVQ_MAX) {
            float *q = &g_uvq[4u * g_uvq_used];
            for (unsigned i = 0; i < m->nv; i++) { q[4 * i] = m->vert[i].u; q[4 * i + 1] = m->vert[i].v; q[4 * i + 2] = 1.0f; q[4 * i + 3] = 0.0f; }
            m->uvq = q;
            g_uvq_used += m->nv;
        }
        for (unsigned i = 0; i < 3u * m->nt; i++)
            if (m->idx[i] >= m->nv) return 0;
        for (unsigned i = 0; i < m->nm; i++) {
            const PlMat *mt = &m->mat[i];
            if ((unsigned)mt->first_tri + mt->tri_count > m->nt) return 0;
            if (!mt->tex_w) continue;
            if (mt->tex_w > 128 || mt->tex_h > 128 || (mt->tex_w & (mt->tex_w - 1)) || (mt->tex_h & (mt->tex_h - 1))) return 0;
            if (!within((size_t)size, mt->tex_off, 1024u + (size_t)mt->tex_w * mt->tex_h, 64)) return 0;
        }
    }
    return 1;
}

static void upload(GSGLOBAL *gs)
{
    uint32_t at = g_vram;
    for (unsigned k = 0; k < g_nmodels; k++) {
        PlModel *m = &g_model[k];
        for (unsigned i = 0; i < m->nm; i++) {
            const PlMat *mt = &m->mat[i];
            GSTEXTURE *t = &m->tex[i];
            memset(t, 0, sizeof *t);
            if (!mt->tex_w) continue;
            int shared = 0;   /* the coarse bodies point at the same pixels as the detailed ones */
            for (unsigned j = 0; j < k && !shared; j++)
                for (unsigned q = 0; q < g_model[j].nm && !shared; q++)
                    if (g_model[j].mat[q].tex_off == mt->tex_off && g_model[j].tex[q].Vram) { *t = g_model[j].tex[q]; shared = 1; }
            if (shared) continue;
            const uint32_t sz = (gsKit_texture_size(mt->tex_w, mt->tex_h, GS_PSM_T8) + 8191u) & ~8191u;
            if (at + sz + 8192u > g_vram + PL_VRAM) continue;
            t->Width = mt->tex_w;
            t->Height = mt->tex_h;
            t->PSM = GS_PSM_T8;
            t->ClutPSM = GS_PSM_CT32;
            t->TBW = (mt->tex_w + 63) / 64;
            t->Mem = (u32 *)(g_file + mt->tex_off + 1024);
            t->Clut = (u32 *)(g_file + mt->tex_off);
            t->Filter = GS_FILTER_LINEAR;
            t->ClutStorageMode = 0;   /* CSM1 */
            t->Vram = at;
            t->VramClut = at + sz;
            at += sz + 8192u;
            gsKit_texture_upload(gs, t);
        }
    }
}

void players_load(GSGLOBAL *gs, const char *map)
{
    g_loaded = 0;
    if (!g_file) return;
    char path[64];
    snprintf(path, sizeof path, "cod4ps2/pl/%.40s.plm", map);
    Arena a = { "players", g_file, PL_FILE_MAX + 64, 0, 0, 0 };
    void *data = NULL;
    const long n = fs_read_file(path, &a, &data);
    if (n <= 0 || data != (void *)g_file || !parse(n)) {
        printf("players: no models for %s (%s)\n", map, fs_last_status());
        return;
    }
    upload(gs);
    g_loaded = 1;
    printf("players: %s, %u/%u tris near, %u/%u far, %u/%u middle\n", map, g_model[0].nt, g_model[1].nt, g_model[2].nt, g_model[3].nt, g_nmodels > 4u ? g_model[4].nt : 0u, g_nmodels > 4u ? g_model[5].nt : 0u);
}

static inline void unpack(uint32_t v, float *x, float *y, float *z)
{
    *x = (float)(v & 2047u) * (1.0f / 16.0f) - 64.0f;
    *y = (float)((v >> 11) & 2047u) * (1.0f / 16.0f) - 64.0f;
    *z = (float)(v >> 22) * (1.0f / 8.0f) - 16.0f;
}

/* The two frames and blend factor for a pose. */
static void frames_for(const PlayerPose *p, unsigned *f0, unsigned *f1, float *t)
{
    unsigned base = 0, count = 1;
    if (p->stance == PLAYER_DEAD) {   /* once through: standing, then the three falling frames */
        const float at = (p->fall < 0.0f ? 0.0f : (p->fall > 1.0f ? 1.0f : p->fall)) * 3.0f;
        const unsigned i = at >= 2.0f ? 2u : (unsigned)at;
        *f0 = i ? 16u + i : 0u;
        *f1 = 17u + i;
        *t = at - (float)i;
        return;
    }
    if (p->stance == PLAYER_PRONE) base = 16;
    else if (p->stance == PLAYER_CROUCH) { base = p->moving ? 10 : 9; count = p->moving ? 6 : 1; }
    else { base = p->moving ? 1 : 0; count = p->moving ? 8 : 1; }
    float ph = p->phase - floorf(p->phase);
    const float at = ph * (float)count;
    unsigned i = (unsigned)at;
    if (i >= count) i = count - 1;
    *t = count > 1 ? at - (float)i : 0.0f;
    *f0 = base + i;
    *f1 = base + (i + 1) % count;
}

static void body_scalar(GSGLOBAL *gs, const SceneView *v, const PlModel *m, unsigned nv, const uint32_t *a, const uint32_t *b, float t,
                        const float mx[3], const float my[3], const float mz[3], const float tr[3])
{
    for (unsigned i = 0; i < nv; i++) {
        float x, y, z;
        unpack(a[i], &x, &y, &z);
        if (t > 0.0f) {
            float x1, y1, z1;
            unpack(b[i], &x1, &y1, &z1);
            x += (x1 - x) * t; y += (y1 - y) * t; z += (z1 - z) * t;
        }
        const float vx = mx[0] * x + my[0] * y + mz[0] * z + tr[0];
        const float vy = mx[1] * x + my[1] * y + mz[1] * z + tr[1];
        const float vz = mx[2] * x + my[2] * y + mz[2] * z + tr[2];
        PlScreen *o = &g_scr[i];
        if (vz < v->near_z) { o->out = OUT_NEAR; continue; }
        const float q = 1.0f / vz;
        const float sx = SCREEN_W * 0.5f + vx * q * v->fx, sy_ = SCREEN_H * 0.5f - vy * q * v->fy;
        uint32_t out = 0;
        if (sx < 0.0f) out |= OUT_LEFT;
        if (sx > (float)SCREEN_W) out |= OUT_RIGHT;
        if (sy_ < 0.0f) out |= OUT_ABOVE;
        if (sy_ > (float)SCREEN_H) out |= OUT_BELOW;
        if (fabsf(sx) > 1700.0f || fabsf(sy_) > 1700.0f) out |= OUT_WILD;   /* the GS coordinates would wrap */
        o->sx = sx; o->sy = sy_; o->out = out;
        if (out & OUT_WILD) continue;
        const PlVert *pv = &m->vert[i];
        const uint8_t l = pv->light;
        int iz = (int)(v->z_a + v->z_b * q);
        if (iz < v->z_min) iz = v->z_min;
        o->g.rgbaq = color_to_RGBAQ(l, l, l, 0x80, q);
        o->g.stq = vertex_to_STQ(pv->u * q, pv->v * q);
        o->g.xyz2 = vertex_to_XYZ2(gs, sx, sy_, iz);
    }

}

/* The body vertices on VU0 (macro mode; nothing else in the program uses it). Per vertex: the two frames' packed positions become float
 * vectors (the integers; the 1/16 and 1/8 steps and the -64/-16 offsets are folded into the matrix), are blended, rotated into the view,
 * divided by depth, and turned into the screen position, the GS fixed-point x/y, the depth integer and s/t/q: about 20 vector operations
 * where the scalar loop needs about 200 instructions. The VU rounds toward zero, so results differ from the FPU's in the last bits. */
typedef union { float f[12]; int32_t i[12]; uint64_t q[6]; } PlOut __attribute__((aligned(16)));
static float g_kc[36] __attribute__((aligned(16)));
static PlOut g_out;

static inline void vu0_load_consts(const float *kc)
{
    __asm__ volatile(
        "lqc2 $vf1, 0(%[kc])\n"
        "lqc2 $vf2, 16(%[kc])\n"
        "lqc2 $vf3, 32(%[kc])\n"
        "lqc2 $vf4, 48(%[kc])\n"
        "lqc2 $vf5, 64(%[kc])\n"
        "lqc2 $vf6, 80(%[kc])\n"
        "lqc2 $vf7, 96(%[kc])\n"
        "lqc2 $vf10, 112(%[kc])\n"
        "lqc2 $vf20, 128(%[kc])\n"
        :
        : [kc] "r"(kc)
        : "memory");
}

static inline void vu0_vertex(uint64_t alo, uint64_t ahi, uint64_t blo, uint64_t bhi, const float *uvq, PlOut *out)
{
    uint64_t qa, qb;
    __asm__ volatile(
        "pcpyld %[qa], %[ahi], %[alo]\n"
        "pcpyld %[qb], %[bhi], %[blo]\n"
        "qmtc2 %[qa], $vf8\n"
        "qmtc2 %[qb], $vf9\n"
        "lqc2 $vf19, 0(%[uv])\n"
        "vitof0.xyzw $vf8, $vf8\n"
        "vitof0.xyzw $vf9, $vf9\n"
        "vsub.xyz $vf9, $vf9, $vf8\n"
        "vmulaw.xyz $ACC, $vf8, $vf0\n"
        "vmaddx.xyz $vf8, $vf9, $vf10\n"
        "vmulaw.xyzw $ACC, $vf7, $vf0\n"
        "vmaddax.xyzw $ACC, $vf4, $vf8\n"
        "vmadday.xyzw $ACC, $vf5, $vf8\n"
        "vmaddz.xyzw $vf11, $vf6, $vf8\n"
        "vdiv $Q, $vf0w, $vf11z\n"
        "vwaitq\n"
        "vmulq.xyzw $vf12, $vf11, $Q\n"
        "vmulq.xyzw $vf18, $vf19, $Q\n"
        "vmulaw.xyzw $ACC, $vf1, $vf0\n"
        "vmaddaq.xyzw $ACC, $vf3, $Q\n"
        "vmadd.xyzw $vf14, $vf12, $vf2\n"
        "vftoi4.xy $vf17, $vf14\n"
        "vftoi0.z $vf17, $vf14\n"
        "vaddz.w $vf17, $vf20, $vf11\n"
        "sqc2 $vf14, 0(%[out])\n"
        "sqc2 $vf17, 16(%[out])\n"
        "sqc2 $vf18, 32(%[out])\n"
        : [qa] "=&r"(qa), [qb] "=&r"(qb)
        : [alo] "r"(alo), [ahi] "r"(ahi), [blo] "r"(blo), [bhi] "r"(bhi), [uv] "r"(uvq), [out] "r"(out)
        : "memory");
}

static void body_vu0(GSGLOBAL *gs, const SceneView *v, const PlModel *m, unsigned nv, const uint32_t *a, const uint32_t *b, float t,
                     const float mx[3], const float my[3], const float mz[3], const float tr[3])
{
    float *k = g_kc;
    k[0] = SCREEN_W * 0.5f; k[1] = SCREEN_H * 0.5f; k[2] = v->z_a; k[3] = 0.0f;            /* screen centre and depth offset */
    k[4] = v->fx; k[5] = -v->fy; k[6] = 0.0f; k[7] = 0.0f;                                  /* focal lengths (y is down on the screen) */
    k[8] = 0.0f; k[9] = 0.0f; k[10] = v->z_b; k[11] = 0.0f;                                 /* depth scale, times 1/z */
    for (int r = 0; r < 3; r++) {
        k[12 + r] = mx[r] * (1.0f / 16.0f);                                                 /* the x step of 1/16 */
        k[16 + r] = my[r] * (1.0f / 16.0f);
        k[20 + r] = mz[r] * (1.0f / 8.0f);                                                  /* the z step of 1/8 */
        k[24 + r] = tr[r] - 64.0f * mx[r] - 64.0f * my[r] - 16.0f * mz[r];                  /* offsets of the packed range */
    }
    k[15] = 0.0f; k[19] = 0.0f; k[23] = 0.0f; k[27] = 0.0f;
    k[28] = t; k[29] = 0.0f; k[30] = 0.0f; k[31] = 0.0f;                                    /* blend factor in x */
    k[32] = 0.0f; k[33] = 0.0f; k[34] = 0.0f; k[35] = 0.0f;
    vu0_load_consts(k);

    uint32_t near_bits;
    memcpy(&near_bits, &v->near_z, sizeof near_bits);   /* positive floats order like their bits, negative ones come out below */
    const int w16 = SCREEN_W * 16, h16 = SCREEN_H * 16, wild16 = 1700 * 16;
    const int blend = t > 0.0f;
    for (unsigned i = 0; i < nv; i++) {
        const uint32_t va = a[i], vb = blend ? b[i] : va;
        const uint64_t alo = (va & 2047u) | ((uint64_t)((va >> 11) & 2047u) << 32), ahi = va >> 22;
        const uint64_t blo = (vb & 2047u) | ((uint64_t)((vb >> 11) & 2047u) << 32), bhi = vb >> 22;
        vu0_vertex(alo, ahi, blo, bhi, &m->uvq[4u * i], &g_out);
        PlScreen *o = &g_scr[i];
        if (g_out.i[7] < (int32_t)near_bits) { o->out = OUT_NEAR; continue; }   /* depth, as bits */
        const int xi = g_out.i[4], yi = g_out.i[5];   /* x and y times 16, cut toward zero */
        uint32_t out = 0;
        if (xi < 0) out |= OUT_LEFT;
        if (xi > w16) out |= OUT_RIGHT;
        if (yi < 0) out |= OUT_ABOVE;
        if (yi > h16) out |= OUT_BELOW;
        if (xi > wild16 || xi < -wild16 || yi > wild16 || yi < -wild16) out |= OUT_WILD;   /* the GS coordinates would wrap */
        o->sx = g_out.f[0]; o->sy = g_out.f[1]; o->out = out;
        if (out & OUT_WILD) continue;
        int ix = xi + gs->OffsetX, iy = yi + gs->OffsetY;
        if (ix < 0) ix = 0;
        if (ix >= 4096 * 16) ix = 4096 * 16 - 1;
        if (iy < 0) iy = 0;
        if (iy >= 4096 * 16) iy = 4096 * 16 - 1;
        int iz = g_out.i[6];
        if (iz < v->z_min) iz = v->z_min;
        const uint32_t l = m->vert[i].light;
        uint64_t *g = (uint64_t *)&o->g;
        g[0] = (uint64_t)(l * 0x010101u | 0x80000000u) | ((uint64_t)g_out.i[10] << 32);   /* colour, and q */
        g[2] = g_out.q[4];                                                                  /* s and t */
        g[4] = (uint64_t)(uint32_t)ix | ((uint64_t)(uint32_t)iy << 16) | ((uint64_t)(uint32_t)iz << 32);
    }
}

#define PL_SELFTEST 0   /* 1: build the numeric check of the VU0 path against the scalar one (51 KB of static memory; prints to the log) */
#if PL_SELFTEST
/* Checks the VU0 path against the scalar one on a real body and prints the worst differences (about once a second of bodies). */
#define PL_TEST_N 800u
static PlScreen g_ref[PL_TEST_N];
static void body_selftest(GSGLOBAL *gs, const SceneView *v, const PlModel *m, const uint32_t *a, const uint32_t *b, float t,
                          const float mx[3], const float my[3], const float mz[3], const float tr[3])
{
    const unsigned nv = m->nv < PL_TEST_N ? m->nv : PL_TEST_N;   /* the first vertices are enough for a numeric check (memory is tight) */
    memcpy(g_ref, g_scr, sizeof(PlScreen) * nv);   /* the VU0 result */
    const uint32_t c0 = ee_cycles();
    body_scalar(gs, v, m, nv, a, b, t, mx, my, mz, tr);
    const uint32_t c_scalar = ee_cycles() - c0;
    const uint32_t c1 = ee_cycles();
    body_vu0(gs, v, m, nv, a, b, t, mx, my, mz, tr);   /* again, for its time (the scalar result is the one compared and drawn) */
    const uint32_t c_vu0 = ee_cycles() - c1;
    memcpy(g_ref, g_scr, sizeof(PlScreen) * nv);
    body_scalar(gs, v, m, nv, a, b, t, mx, my, mz, tr);
    unsigned flag_diff = 0, near_wild_diff = 0, both = 0, tag_bad = 0;
    float max_sx = 0.0f, max_sy = 0.0f, max_s = 0.0f, max_t = 0.0f;
    int max_x = 0, max_y = 0, max_z = 0, max_col = 0;
    for (unsigned i = 0; i < nv; i++) {
        const PlScreen *r = &g_ref[i], *c = &g_scr[i];   /* r: VU0, c: scalar */
        if (r->out != c->out) {
            flag_diff++;
            if (((r->out ^ c->out) & (OUT_NEAR | OUT_WILD))) near_wild_diff++;
        }
        if ((r->out | c->out) & (OUT_NEAR | OUT_WILD)) continue;
        both++;
        float d = fabsf(r->sx - c->sx); if (d > max_sx) max_sx = d;
        d = fabsf(r->sy - c->sy); if (d > max_sy) max_sy = d;
        d = fabsf(r->g.stq.st.s - c->g.stq.st.s); if (d > max_s) max_s = d;
        d = fabsf(r->g.stq.st.t - c->g.stq.st.t); if (d > max_t) max_t = d;
        int e = abs((int)r->g.xyz2.xyz.x - (int)c->g.xyz2.xyz.x); if (e > max_x) max_x = e;
        e = abs((int)r->g.xyz2.xyz.y - (int)c->g.xyz2.xyz.y); if (e > max_y) max_y = e;
        e = abs((int)r->g.xyz2.xyz.z - (int)c->g.xyz2.xyz.z); if (e > max_z) max_z = e;
        e = abs((int)r->g.rgbaq.color.components.rgba - (int)c->g.rgbaq.color.components.rgba); if (e > max_col) max_col = e;
        if (r->g.rgbaq.tag != c->g.rgbaq.tag || r->g.stq.tag != c->g.stq.tag || r->g.xyz2.tag != c->g.xyz2.tag) tag_bad++;
    }
    printf("players: VU0 vs scalar, %u vertices (%u drawn by both): flags differ %u (near/wild %u), sx %.4f sy %.4f px, xyz2 x %d y %d (1/16 px) z %d, s %.5f t %.5f, colour %d, tags %u; cycles a vertex: scalar %u, VU0 %u, blend %.2f" "\n", nv, both, flag_diff, near_wild_diff,
           (double)max_sx, (double)max_sy, max_x, max_y, max_z, (double)max_s, (double)max_t, max_col, tag_bad, (unsigned)(c_scalar / nv), (unsigned)(c_vu0 / nv), (double)t);
}

#endif

/* One body; returns the triangles sent. */
static unsigned draw_one(GSGLOBAL *gs, const SceneView *v, const PlayerPose *p, PlModel *m)
{
    unsigned f0, f1;
    float t;
    frames_for(p, &f0, &f1, &t);
    const uint32_t *a = m->frames + f0 * m->nv, *b = m->frames + f1 * m->nv;

    /* model (x forward, y left, z up, inches) -> view (right, up, forward, metres): a 3x3 and a translation */
    const float cy = cosf(p->yaw * 0.017453292f) * PL_UNIT, sy = sinf(p->yaw * 0.017453292f) * PL_UNIT;
    const float axis_x[3] = { cy, 0.0f, sy }, axis_y[3] = { -sy, 0.0f, cy }, axis_z[3] = { 0.0f, PL_UNIT, 0.0f };   /* scene axes: (x, z-up, y) */
    const float org[3] = { p->origin[0] * PL_UNIT - v->pos[0], p->origin[2] * PL_UNIT - v->pos[1], p->origin[1] * PL_UNIT - v->pos[2] };
    const float *basis[3] = { v->right, v->up, v->fwd };
    float mx[3], my[3], mz[3], tr[3];
    for (int r = 0; r < 3; r++) {
        const float *e = basis[r];
        mx[r] = axis_x[0] * e[0] + axis_x[1] * e[1] + axis_x[2] * e[2];
        my[r] = axis_y[0] * e[0] + axis_y[1] * e[1] + axis_y[2] * e[2];
        mz[r] = axis_z[0] * e[0] + axis_z[1] * e[1] + axis_z[2] * e[2];
        tr[r] = org[0] * e[0] + org[1] * e[1] + org[2] * e[2];
    }

    const uint32_t pc0 = ee_cycles();
    if (g_pl_vu0 && m->uvq) {
        body_vu0(gs, v, m, m->nv, a, b, t, mx, my, mz, tr);
#if PL_SELFTEST
        static unsigned tested;
        if (++tested % 600u == 1u) body_selftest(gs, v, m, a, b, t, mx, my, mz, tr);
#endif
    } else body_scalar(gs, v, m, m->nv, a, b, t, mx, my, mz, tr);
    const uint32_t pc1 = ee_cycles();
    perf_add(PERF_PL_V, pc1 - pc0);
    perf_add(PERF_PL_NV, m->nv);
    unsigned sent = 0;
    for (unsigned mi = 0; mi < m->nm; mi++) {
        GSTEXTURE *tex = &m->tex[mi];
        if (!tex->Vram) continue;
        const uint16_t *id = m->idx + 3u * m->mat[mi].first_tri;
        unsigned n = 0;
        for (unsigned k = 0; k < m->mat[mi].tri_count; k++, id += 3) {
            const PlScreen *s0 = &g_scr[id[0]], *s1 = &g_scr[id[1]], *s2 = &g_scr[id[2]];
            /* a triangle reaching behind the near plane is dropped: only possible when standing inside someone */
            if (((s0->out | s1->out | s2->out) & (OUT_NEAR | OUT_WILD)) || (s0->out & s1->out & s2->out)) continue;
            if ((s1->sx - s0->sx) * (s2->sy - s0->sy) - (s1->sy - s0->sy) * (s2->sx - s0->sx) <= 0.0f) continue;   /* back face */
            g_list[n] = s0->g; g_list[n + 1] = s1->g; g_list[n + 2] = s2->g;
            n += 3;
            if (n == PL_STQ) { gsKit_prim_list_triangle_goraud_texture_stq_3d(gs, tex, (int)n, g_list); sent += n / 3u; n = 0; }
        }
        if (n) { gsKit_prim_list_triangle_goraud_texture_stq_3d(gs, tex, (int)n, g_list); sent += n / 3u; }
    }
    perf_add(PERF_PL_T, ee_cycles() - pc1);
    perf_add(PERF_PL_NT, m->nt);
    if (p->firing) {   /* the muzzle point is stored per frame, after the vertices */
        float x, y, z;
        unpack(m->frames[PL_FRAMES * m->nv + f0], &x, &y, &z);
        const float vx = mx[0] * x + my[0] * y + mz[0] * z + tr[0];
        const float vy = mx[1] * x + my[1] * y + mz[1] * z + tr[1];
        const float vz = mx[2] * x + my[2] * y + mz[2] * z + tr[2];
        if (vz > 0.5f) {
            const float q = 1.0f / vz;
            int iz = (int)(v->z_a + v->z_b / (vz - 0.15f));   /* a little nearer than the muzzle, still behind walls */
            if (iz < v->z_min) iz = v->z_min;
            fx_flash(gs, SCREEN_W * 0.5f + vx * q * v->fx, SCREEN_H * 0.5f - vy * q * v->fy, 7.0f * PL_UNIT * q * v->fx, iz, ee_cycles() >> 8);
        }
    }
    return sent;
}

/* A sphere around the body in any pose (centre 32 in above the feet, radius 70 in) against the view. *depth: along the view. */
static int in_view(const SceneView *v, const float origin[3], float *depth)
{
    const float d[3] = { origin[0] * PL_UNIT - v->pos[0], (origin[2] + 32.0f) * PL_UNIT - v->pos[1], origin[1] * PL_UNIT - v->pos[2] };
    const float z = d[0] * v->fwd[0] + d[1] * v->fwd[1] + d[2] * v->fwd[2];
    const float x = d[0] * v->right[0] + d[1] * v->right[1] + d[2] * v->right[2];
    const float y = d[0] * v->up[0] + d[1] * v->up[1] + d[2] * v->up[2];
    const float r = 70.0f * PL_UNIT;
    *depth = z;
    return !(z < -r || fabsf(x) > fmaxf(z, 0.0f) * (SCREEN_W * 0.5f) / v->fx + 1.5f * r || fabsf(y) > fmaxf(z, 0.0f) * (SCREEN_H * 0.5f) / v->fy + 1.5f * r);
}

int players_in_view(const Camera *c, const float origin[3])
{
    SceneView v;
    float z;
    scene_view(c, &v);
    return in_view(&v, origin, &z);
}

unsigned players_draw(GSGLOBAL *gs, const Camera *c, const PlayerPose *p, unsigned n, uint8_t *drawn)
{
    memset(drawn, 0, n);
    if (!g_loaded) return 0;
    SceneView v;
    scene_view(c, &v);

    unsigned order[PL_MAX_DRAW], m = 0;
    float depth[PL_MAX_DRAW];
    for (unsigned i = 0; i < n; i++) {
        float z;
        if (!in_view(&v, p[i].origin, &z)) {
            drawn[i] = 1;   /* not in view */
            continue;
        }
        if (m == PL_MAX_DRAW) continue;
        unsigned at = m++;
        while (at && depth[at - 1] > z) { depth[at] = depth[at - 1]; order[at] = order[at - 1]; at--; }
        depth[at] = z;
        order[at] = i;
    }

    unsigned sent = 0;
    gsKit_set_clamp(gs, GS_CMODE_REPEAT);
    for (unsigned k = 0; k < m; k++) {
        const unsigned i = order[k];
        const float metres = depth[k] * 400.0f / v.fx;
        const unsigned tier = metres > PL_FAR ? 2u : (g_pl_mid && g_nmodels > 4u && metres > PL_MID) ? 4u : 0u;
        PlModel *model = &g_model[tier + (p[i].axis ? 1u : 0u)];
        if (sent + model->nt / 2u > PL_TRI_BUDGET) break;   /* about half of a body faces the camera */
        sent += draw_one(gs, &v, &p[i], model);
        drawn[i] = 1;
    }
    gsKit_set_clamp(gs, GS_CMODE_CLAMP);
    return sent;
}
