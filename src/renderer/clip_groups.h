/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_CLIP_GROUPS_H
#define COD4PS2_CLIP_GROUPS_H

#include <stdint.h>

#define CLIP_GROUP_TRIS 16u
#define CLIP_GROUP_MIN 32u        /* plain prop batches below this are cheaper to transform whole */
#define CLIP_GROUP_MIN_WORLD 4u   /* plain world batches: mostly off screen, a box pays off almost at once */

/* Exact min/max in the original quantised batch coordinates. */
typedef struct { uint16_t lo[3], hi[3]; } ClipGroup;

static inline void clip_group_extend(ClipGroup *g, const uint16_t p[3])
{
    for (unsigned k = 0; k < 3; k++) {
        if (p[k] < g->lo[k]) g->lo[k] = p[k];
        if (p[k] > g->hi[k]) g->hi[k] = p[k];
    }
}

/* Each row is monotone in each input for a fixed matrix. Evaluate its
 * extrema with exactly the same operation order as draw_batch. */
static inline void clip_group_range(const ClipGroup *g, const float m[3], float t, float *lo, float *hi)
{
    float l = t, h = t;
    for (unsigned k = 0; k < 3; k++) {
        const float a = g->lo[k] * m[k], b = g->hi[k] * m[k];
        l += a < b ? a : b;
        h += a < b ? b : a;
    }
    *lo = l;
    *hi = h;
}

/* Skip EE work only if every corner avoids the VU reject margin, or
 * every corner is outside a common EE plane. Keep equality at the edges. */
static inline int clip_group_needed(const ClipGroup *g, const float m[3][3], const float t[3],
                                    float lx, float ly, float gx, float gy, float near_z)
{
    float x0, x1, y0, y1, z0, z1;
    clip_group_range(g, m[2], t[2], &z0, &z1);
    if (z1 < near_z) return 0;
    clip_group_range(g, m[0], t[0], &x0, &x1);
    if (x0 > gx * z1 || -x1 > gx * z1) return 0;
    clip_group_range(g, m[1], t[1], &y0, &y1);
    if (y0 > gy * z1 || -y1 > gy * z1) return 0;
    return z0 < near_z * 1.005f || x1 > lx * z0 || -x0 > lx * z0 ||
           y1 > ly * z0 || -y0 > ly * z0;
}

#endif
