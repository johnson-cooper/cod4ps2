/* Measurement tool, not a test: how many strip vertices the VU1 world path sends per triangle for a render pack, and how few any
 * stripifier could send. Runs the game's own strip_build() on the game's own clusters (batch_groups and its helpers are copies of
 * the ones in src/renderer/vu1_world.c: keep them in step) and prints, for the world batches:
 *   actual   vertices strip_build produces for the clusters (what the console sends before cluster culling)
 *   whole    the same without cutting batches into clusters (what the culling costs in strip length)
 *   bound    the fewest a strip scheme can send for those clusters: triangles + 2 per connected group of triangles, where two
 *            triangles are joined if they share an edge with identical vertex records wound the other way round; padded to a
 *            multiple of four per cluster like strip_build. No algorithm can beat it; it ignores the 72-vertex runs.
 * Usage: survey_strips PACK.rnd [cluster_triangles]
 * SPDX-License-Identifier: GPL-3.0-only */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "renderer/rms.h"
#include "renderer/strip.h"

static unsigned CL_TRIS = 32u;
#define CL_MIN 8u
#define CL_MISC 54u
#define VU_WORLD_SCALE 0.0254f
#define MAXT 16384u

static int keeps_order(const Rms *r, const RmsBatch *b) { return (r->materials[b->material].flags & (RMS_MF_DECAL | RMS_MF_BLEND)) != 0; }

static void tri_pos(const RmsBatch *b, const float ext[3], const RmsVert *bv, const uint16_t *ix, unsigned t, float p[3][3])
{
    for (int j = 0; j < 3; j++) {
        const RmsVert *q = &bv[ix[3 * t + j]];
        const float w0 = b->mins[0] + q->p[0] * ext[0], w1 = b->mins[1] + q->p[1] * ext[1], w2 = b->mins[2] + q->p[2] * ext[2];
        p[j][0] = w0 * VU_WORLD_SCALE; p[j][1] = w2 * VU_WORLD_SCALE; p[j][2] = w1 * VU_WORLD_SCALE;
    }
}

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
        key[t] = (uint8_t)k;
        order[at[k]++] = t;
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

static unsigned uf_find(unsigned *p, unsigned x)
{
    while (p[x] != x) { p[x] = p[p[x]]; x = p[x]; }
    return x;
}

/* Connected groups of the triangles ix[0..n): joined across an edge a->b of one and b->a of the other. */
static unsigned groups(const uint16_t *ix, unsigned n)
{
    static unsigned parent[MAXT];
    for (unsigned i = 0; i < n; i++) parent[i] = i;
    for (unsigned i = 0; i < n; i++)
        for (unsigned e = 0; e < 3; e++) {
            const uint16_t a = ix[3 * i + e], b = ix[3 * i + (e + 1) % 3];
            for (unsigned j = i + 1; j < n; j++)
                for (unsigned f = 0; f < 3; f++)
                    if (ix[3 * j + f] == b && ix[3 * j + (f + 1) % 3] == a) parent[uf_find(parent, i)] = uf_find(parent, j);
        }
    unsigned g = 0;
    for (unsigned i = 0; i < n; i++) g += uf_find(parent, i) == i;
    return g;
}

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) { printf("usage: survey_strips PACK.rnd [cluster_triangles]\n"); return 1; }
    if (argc > 2) CL_TRIS = (unsigned)atoi(argv[2]);
    if (CL_TRIS < 3u || CL_TRIS > 255u) { printf("cluster size 3..255\n"); return 1; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)size + 64);
    uint8_t *at = buf + (64 - (uintptr_t)buf % 64) % 64;
    if (fread(at, 1, (size_t)size, f) != (size_t)size) { printf("short read\n"); return 1; }
    fclose(f);
    Pak pak;
    Rms r;
    const char *err = "";
    if (!pak_open(&pak, at, (size_t)size, &err) || !rms_load(&r, &pak, &err)) { printf("load failed: %s\n", err); return 1; }

    static uint8_t key[MAXT];
    static uint32_t order[MAXT], gstart[MAXT + 2u];
    static uint16_t tmp[3u * MAXT];
    static uint16_t sv[4u * MAXT];
    static uint8_t sf[4u * MAXT];
    unsigned long tris = 0, actual = 0, whole = 0, bound = 0, wbound = 0, clusters = 0, plain_tris = 0, plain_verts = 0, skipped = 0;
    for (uint32_t i = 0; i < r.n_world_batches; i++) {
        const RmsBatch *b = &r.batches[i];
        const unsigned nt = b->n_indices / 3u;
        const uint16_t *ix = r.indices + b->first_index;
        if (nt > MAXT) { skipped++; continue; }
        if (keeps_order(&r, b) || nt <= 1u) {   /* the game strips these whole, in list order */
            plain_tris += nt;
            plain_verts += strip_build(ix, nt, keeps_order(&r, b), NULL, NULL);
            continue;
        }
        tris += nt;
        whole += strip_build(ix, nt, 0, NULL, NULL);
        wbound += (nt + 2u * groups(ix, nt) + 3u) & ~3ul;
        const unsigned ng = batch_groups(&r, b, key, order, gstart);
        clusters += ng;
        for (unsigned g = 0; g < ng; g++) {
            const unsigned n = gstart[g + 1] - gstart[g];
            for (unsigned k = 0; k < n; k++)
                for (unsigned j = 0; j < 3; j++) tmp[3u * k + j] = ix[3u * order[gstart[g] + k] + j];
            actual += strip_build(tmp, n, 0, NULL, NULL);
            bound += (n + 2u * groups(tmp, n) + 3u) & ~3ul;
        }
        (void)sv; (void)sf;
    }
    printf("clusters of up to %u triangles: %lu triangles in %lu clusters (%.1f each), plus %lu list-order triangles (decals, blends) sending %lu vertices\n",
           CL_TRIS, tris, clusters, clusters ? (double)tris / (double)clusters : 0.0, plain_tris, plain_verts);
    printf("  actual %lu vertices = %.3f per triangle | whole batches %lu = %.3f | bound for these clusters %lu = %.3f | bound for whole batches %lu = %.3f%s\n",
           actual, (double)actual / (double)tris, whole, (double)whole / (double)tris, bound, (double)bound / (double)tris, wbound,
           (double)wbound / (double)tris, skipped ? " (some batches skipped)" : "");
    return 0;
}
