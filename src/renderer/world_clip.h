/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_WORLD_CLIP_H
#define COD4PS2_WORLD_CLIP_H

#define WORLD_CLIP_CAP 12
#define WORLD_NEAR_Z 0.15f
typedef struct { float x, y, z, u, v; } CV;   /* camera-space vertex + texel UV */

static inline float clip_distance(const CV *p, int plane, float gx, float gy)
{
    switch (plane) {
    case 0: return p->z - WORLD_NEAR_Z;
    case 1: return gx * p->z - p->x;
    case 2: return gx * p->z + p->x;
    case 3: return gy * p->z - p->y;
    default: return gy * p->z + p->y;
    }
}

/* Start at vertex zero as before. Carry the next distance around the polygon
 * so each corner is evaluated once, including the closing edge. */
static int clip_plane(const CV *in, int n, CV *out, int plane, float gx, float gy)
{
    int m = 0;
    const float first = clip_distance(in, plane, gx, gy);
    float da = first;
    for (int i = 0; i < n; i++) {
        const CV *a = &in[i], *b = i + 1 < n ? a + 1 : in;
        const float db = i + 1 < n ? clip_distance(b, plane, gx, gy) : first;
        if (da >= 0 && m < WORLD_CLIP_CAP)
            out[m++] = *a;
        if ((da >= 0) != (db >= 0) && m < WORLD_CLIP_CAP) {
            float t = da / (da - db);
            out[m++] = (CV){a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t, a->z + (b->z - a->z) * t,
                            a->u + (b->u - a->u) * t, a->v + (b->v - a->v) * t};
        }
        da = db;
    }
    return m;
}

/* Both arrays hold WORLD_CLIP_CAP vertices. The caller consumes the final
 * buffer directly, with no copy per plane. Keep near then X then Y order. */
static CV *clip_polygon(CV *src, CV *dst, int *count, unsigned planes, float gx, float gy)
{
    int n = *count;
    for (int plane = 0; plane < 5 && n > 0; plane++) {
        if (!(planes & (1u << plane))) continue;
        n = clip_plane(src, n, dst, plane, gx, gy);
        CV *tmp = src;
        src = dst;
        dst = tmp;
    }
    *count = n;
    return src;
}

#endif
