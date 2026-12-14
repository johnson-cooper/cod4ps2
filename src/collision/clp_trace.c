/* CoD4PS2 - swept hull traces against the static world brushes ("CLP" data).
 *
 * Follows cod4-decomp (GPL-3.0-only, c468876) crates/sim/src/cm/{query,brushes,tw}.rs: CM_BoxTrace for the world model,
 * the BSP walk, the leaf-brush k-d walk and single-brush clipping, with the same arithmetic order. Written from reading
 * that code (query.rs, brushes.rs, tw.rs, mesh.rs). Covers the world model: brushes and terrain triangles with partition borders.
 * NOT ported: brush submodels (doors, movers), temp box models and capsule entities, trace_model on anything but the world.
 * SPDX-License-Identifier: GPL-3.0-only */
#include <math.h>
#include <string.h>

#include "collision/clp.h"
#include "collision/clp_trace.h"

#define NEVER 1.0e30f
#define TR_EPS 0.125f
#define PARALLEL_EPS (1.0f / 2097152.0f)
#define WALKABLE_NORMAL_Z 0.7f
#define MAX_TEST_LEAFS 1024
#define SIGHT_BRUSHES 65535u      /* brush numbers are kept in 16 bits, as the tree's lists have them */
#define SIGHT_TRI 0x80000000u     /* a sight hint that names a terrain triangle */

typedef struct {
    int32_t contents;
    float start[3], end[3], inv_delta[3], size[3];
    float delta[3], delta_len, delta_len_sq, midpoint[3], half_delta[3], half_delta_abs[3];
    float bounds[2][3];
    int is_point, axial_cull_only;
    float radius, offset_z, radius_offset[3], bounding_radius;
    int any_hit;        /* a sight line: the first hit ends the trace (fraction is then forced to 0) */
    uint32_t hit;       /* any_hit: what was hit, as a sight hint (brush index, or SIGHT_TRI | triangle) */
} Tw;

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float fminf2(float a, float b) { return a < b ? a : b; }
static float fmaxf2(float a, float b) { return a > b ? a : b; }

static void tw_init(Tw *tw, const float start[3], const float end[3], const float mins[3], const float maxs[3], int32_t contents)
{
    tw->contents = contents;
    tw->any_hit = 0;
    tw->hit = CLP_NO_HINT;
    for (int i = 0; i < 3; i++) {
        float offset = (mins[i] + maxs[i]) * 0.5f;
        tw->size[i] = maxs[i] - offset;
        tw->start[i] = start[i] + offset;
        tw->end[i] = end[i] + offset;
        tw->midpoint[i] = (tw->start[i] + tw->end[i]) * 0.5f;
        tw->delta[i] = tw->end[i] - tw->start[i];
        tw->half_delta[i] = tw->delta[i] * 0.5f;
        tw->half_delta_abs[i] = fabsf(tw->half_delta[i]);
        float diff = tw->start[i] - tw->end[i];
        tw->inv_delta[i] = diff == 0.0f ? 0.0f : 1.0f / diff;
    }
    tw->delta_len_sq = tw->delta[0] * tw->delta[0] + tw->delta[1] * tw->delta[1] + tw->delta[2] * tw->delta[2];
    tw->delta_len = sqrtf(tw->delta_len_sq);
    tw->radius = fminf2(tw->size[0], tw->size[2]);
    tw->bounding_radius = sqrtf(tw->size[0] * tw->size[0] + tw->size[1] * tw->size[1] + tw->size[2] * tw->size[2]);
    tw->offset_z = tw->size[2] - tw->radius;
    for (int i = 0; i < 2; i++) {
        tw->bounds[0][i] = fminf2(tw->start[i], tw->end[i]) - tw->radius;
        tw->bounds[1][i] = fmaxf2(tw->start[i], tw->end[i]) + tw->radius;
    }
    float reach = tw->offset_z + tw->radius;
    tw->bounds[0][2] = fminf2(tw->start[2], tw->end[2]) - reach;
    tw->bounds[1][2] = fmaxf2(tw->start[2], tw->end[2]) + reach;
    {
        float total0 = tw->bounds[1][0] - tw->bounds[0][0], total1 = tw->bounds[1][1] - tw->bounds[0][1], total2 = tw->bounds[1][2] - tw->bounds[0][2];
        float octant = tw->size[0] * tw->size[1] * tw->size[2];
        tw->axial_cull_only = total0 * total1 * total2 < octant * 16.0f * tw->delta_len;
    }
    tw->is_point = tw->size[0] + tw->size[1] + tw->size[2] == 0.0f;
    tw->radius_offset[0] = tw->radius;
    tw->radius_offset[1] = tw->radius;
    tw->radius_offset[2] = tw->radius + tw->offset_z;
}

/* CM_TraceBox: true when the swept centre cannot touch mins..maxs (grown by the hull) before `fraction`. */
static int tw_misses_box(const Tw *tw, const float mins[3], const float maxs[3], float fraction)
{
    float enter = 0.0f, sign = -1.0f;
    const float *bounds = mins;
    for (;;) {
        for (int t = 0; t < 3; t++) {
            float d1 = (tw->start[t] - bounds[t]) * sign;
            float d2 = (tw->end[t] - bounds[t]) * sign;
            if (d1 <= 0.0f) {
                if (d2 > 0.0f) {
                    float f = d1 * tw->inv_delta[t] * sign;
                    if (f <= enter) return 1;
                    if (f < fraction) fraction = f;
                }
            } else {
                if (d2 > 0.0f) return 1;
                float f = d1 * tw->inv_delta[t] * sign;
                if (fraction <= f) return 1;
                if (enter < f) enter = f;
            }
        }
        if (sign == 1.0f) return 0;
        sign = 1.0f;
        bounds = maxs;
    }
}

typedef struct { int side; float near_end, far_start; } Split;

static Split split_seg(float t1, float t2, float offset)
{
    float diff = t2 - t1, abs = fabsf(diff);
    Split s;
    float near_end, far_start;
    if (abs <= PARALLEL_EPS) {
        s.side = 0; near_end = 1.0f; far_start = 0.0f;
    } else {
        float v = diff < 0.0f ? t1 : -t1;
        float inv = 1.0f / abs;
        s.side = diff >= 0.0f;
        near_end = (v + offset) * inv;
        far_start = (v - offset) * inv;
    }
    s.near_end = near_end < 1.0f ? near_end : 1.0f;
    s.far_start = far_start > 0.0f ? far_start : 0.0f;
    return s;
}

static void lerp4(float out[4], const float a[4], const float b[4], float t)
{
    for (int i = 0; i < 4; i++) out[i] = (b[i] - a[i]) * t + a[i];
}

/* Resolved plane of a node / brush side: unresolved planes never constrain (z plane at "infinity"). */
static void plane_of(const Clp *c, uint32_t idx, float n[3], float *dist, int *kind)
{
    if (idx == CLP_NONE || idx >= c->n_planes) {
        n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f; *dist = NEVER; *kind = 2;
        return;
    }
    const ClpPlane *p = &c->planes[idx];
    n[0] = p->n[0]; n[1] = p->n[1]; n[2] = p->n[2]; *dist = p->dist; *kind = p->kind > 3 ? 3 : p->kind;
}

uint32_t clp_stat[4];

void clp_trace_init(ClpTrace *t)
{
    memset(t, 0, sizeof *t);
    t->fraction = 1.0f;
    t->material = 0xFFFFFFFFu;
}


/* ------------------------------------------------------------------ terrain: collision AABB trees over triangle partitions
 * (cm/mesh.rs): swept-capsule vs triangle (face, edge, vertex), partition borders, and the stationary overlap test. */

typedef struct { float v[3]; } V3;
static V3 v3(const float *p) { V3 r = { { p[0], p[1], p[2] } }; return r; }
static V3 v_sub(V3 a, V3 b) { V3 r = { { a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2] } }; return r; }
static V3 v_add(V3 a, V3 b) { V3 r = { { a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2] } }; return r; }
static float v_dot(V3 a, V3 b) { return a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2]; }
static V3 v_cross(V3 a, V3 b)
{
    V3 r = { { a.v[1] * b.v[2] - a.v[2] * b.v[1], a.v[2] * b.v[0] - a.v[0] * b.v[2], a.v[0] * b.v[1] - a.v[1] * b.v[0] } };
    return r;
}
static V3 v_scale(V3 a, float s) { V3 r = { { a.v[0] * s, a.v[1] * s, a.v[2] * s } }; return r; }
static V3 v_mad(V3 a, float s, V3 b) { V3 r = { { a.v[0] + b.v[0] * s, a.v[1] + b.v[1] * s, a.v[2] + b.v[2] * s } }; return r; }   /* a + b*s */
static float v_len_sq(V3 a) { return v_dot(a, a); }
static V3 v_normalize(V3 a, float *len_out)
{
    float len = sqrtf(v_len_sq(a));
    if (len_out) *len_out = len;
    return len == 0.0f ? a : v_scale(a, 1.0f / len);
}
static float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

typedef enum { EDGE_HITS, EDGE_MISSES, EDGE_MAY_HIT_V0, EDGE_MAY_HIT_V1 } Edge;

static void tri_verts(const Clp *c, uint32_t tri, V3 out[3])
{
    for (int k = 0; k < 3; k++) out[k] = v3(&c->verts[3u * c->tri_indices[3u * tri + (uint32_t)k]]);
}

static int edge_walkable(const Clp *c, uint32_t n)
{
    return (n >> 3) < c->n_tri_walkable && (c->tri_walkable[n >> 3] & (1u << (n & 7u))) != 0;
}

static int cull_box(const Tw *tw, V3 origin, V3 half)
{
    float c[3], h[3];
    for (int i = 0; i < 3; i++) { c[i] = tw->midpoint[i] - origin.v[i]; h[i] = half.v[i] + tw->size[i]; }
    const float *hd = tw->half_delta, *ha = tw->half_delta_abs;
    if (fabsf(c[0]) > h[0] + ha[0] || fabsf(c[1]) > h[1] + ha[1] || fabsf(c[2]) > h[2] + ha[2]) return 1;
    if (tw->axial_cull_only) return 0;
    return fabsf(c[2] * hd[1] - c[1] * hd[2]) > h[1] * ha[2] + h[2] * ha[1] ||
           fabsf(c[0] * hd[2] - c[2] * hd[0]) > h[2] * ha[0] + h[0] * ha[2] ||
           fabsf(c[1] * hd[0] - c[0] * hd[1]) > h[0] * ha[1] + h[1] * ha[0];
}

static Edge trace_sphere_edge(const Tw *tw, V3 sphere_start, V3 v0, V3 v0_v1, ClpTrace *trace)
{
    V3 delta = v3(tw->delta);
    V3 start_delta = v_sub(sphere_start, v0);
    V3 perp = v_cross(v0_v1, delta);
    float scaled_dist = v_dot(start_delta, perp);
    float perp_len_sq = v_len_sq(perp);
    float radius = tw->radius + TR_EPS;
    float disc = radius * radius * perp_len_sq - scaled_dist * scaled_dist;
    if (disc <= 0.0f) return EDGE_MISSES;
    float edge_len_sq = v_len_sq(v0_v1);
    float f = sqrtf(disc * edge_len_sq) / perp_len_sq;
    float t_scaled = v_dot(v_cross(start_delta, v0_v1), perp);
    float t = t_scaled / perp_len_sq;
    if (t + f < 0.0f) return EDGE_MISSES;
    float enter = t - f;
    if (trace->fraction <= enter) return EDGE_MISSES;
    if (enter >= 0.0f) {
        V3 hit = v_mad(start_delta, enter, delta);
        float proj = -v_dot(hit, v0_v1);
        if (proj <= 0.0f) return EDGE_MAY_HIT_V0;
        if (edge_len_sq <= proj) return EDGE_MAY_HIT_V1;
        V3 n = v_mad(hit, proj / edge_len_sq, v0_v1);
        n = v_scale(n, 1.0f / radius);
        memcpy(trace->normal, n.v, sizeof n.v);
        trace->fraction = enter;
        return EDGE_HITS;
    }
    float proj = -v_dot(start_delta, v0_v1);
    if (proj <= 0.0f) return EDGE_MAY_HIT_V0;
    if (edge_len_sq <= proj) return EDGE_MAY_HIT_V1;
    V3 n = v_mad(start_delta, proj / edge_len_sq, v0_v1);
    if (v_dot(n, delta) >= 0.0f) return EDGE_MISSES;
    n = v_normalize(n, NULL);
    memcpy(trace->normal, n.v, sizeof n.v);
    trace->fraction = 0.0f;
    float inner = tw->radius * tw->radius * perp_len_sq - scaled_dist * scaled_dist;
    trace->start_solid = edge_len_sq * inner > t_scaled * t_scaled;
    return EDGE_HITS;
}

static void trace_sphere_vertex(const Tw *tw, int walkable, V3 sphere_start, V3 v, ClpTrace *trace)
{
    V3 delta = v_sub(sphere_start, v);
    float b = v_dot(v3(tw->delta), delta);
    if (b >= 0.0f) return;
    float delta_len_sq = v_dot(delta, delta);
    float reach = tw->radius + TR_EPS;
    float c = delta_len_sq - reach * reach;
    if (c <= 0.0f) {
        V3 n = v_scale(delta, 1.0f / sqrtf(delta_len_sq));
        memcpy(trace->normal, n.v, sizeof n.v);
        trace->walkable = (uint8_t)walkable;
        trace->fraction = 0.0f;
        if (delta_len_sq < tw->radius * tw->radius) trace->start_solid = 1;
        return;
    }
    float a = tw->delta_len_sq;
    float b_sq = b * b;
    float disc = b_sq - a * c;
    if (disc < b_sq * 0.001f) return;
    float frac = (-sqrtf(disc) - b) / a;
    if (trace->fraction <= frac) return;
    V3 n = v_scale(v_mad(delta, frac, v3(tw->delta)), 1.0f / reach);
    n = v_scale(n, (3.0f - v_len_sq(n)) * 0.5f);   /* one Newton step towards unit length, as the original does */
    memcpy(trace->normal, n.v, sizeof n.v);
    trace->walkable = (uint8_t)walkable;
    trace->fraction = frac;
}

static void trace_sphere_border(const Tw *tw, const ClpBorder *border, float offset_z, ClpTrace *trace)
{
    const float *eq = border->dist_eq;
    V3 v0 = { { eq[1] * border->start + eq[0] * eq[2], eq[1] * eq[2] - eq[0] * border->start, border->z_base } };
    float end = border->start + border->length;
    V3 v1 = { { end * eq[1] + eq[0] * eq[2], eq[1] * eq[2] - end * eq[0], border->z_slope * border->length + border->z_base } };
    V3 sphere_start = v3(tw->start);
    sphere_start.v[2] += offset_z;
    Edge e = trace_sphere_edge(tw, sphere_start, v0, v_sub(v0, v1), trace);
    if (e == EDGE_MAY_HIT_V0) trace_sphere_vertex(tw, 0, sphere_start, v0, trace);
    else if (e == EDGE_MAY_HIT_V1) trace_sphere_vertex(tw, 0, sphere_start, v1, trace);
}

static void trace_capsule_border(const Tw *tw, const ClpBorder *border, ClpTrace *trace)
{
    const float *eq = border->dist_eq;
    float delta_dot = eq[1] * tw->delta[1] + eq[0] * tw->delta[0];
    if (delta_dot >= 0.0f) return;
    float radius = tw->radius + TR_EPS;
    float start_dist = eq[1] * tw->start[1] + eq[0] * tw->start[0] - eq[2];
    float t = (radius - start_dist) / delta_dot;
    if (trace->fraction <= t || -radius > t * tw->delta_len) return;
    V3 end = v_mad(v3(tw->start), t, v3(tw->delta));
    float s = eq[1] * end.v[0] - eq[0] * end.v[1] - border->start;

    if (s < 0.0f || border->length < s) {
        float along = s < 0.0f ? border->start : border->start + border->length;
        float post_x = eq[1] * along + eq[0] * eq[2];
        float post_y = eq[1] * eq[2] - eq[0] * along;
        float off0 = tw->start[0] - post_x, off1 = tw->start[1] - post_y;
        float delta_dot_off = off1 * tw->delta[1] + off0 * tw->delta[0];
        if (delta_dot_off >= 0.0f) return;
        float off_len_sq = off1 * off1 + off0 * off0;
        float c = off_len_sq - radius * radius;
        if (c < 0.0f) {
            float post_z = s < 0.0f ? border->z_base : border->z_slope * border->length + border->z_base;
            if (fabsf(post_z - tw->start[2]) <= tw->offset_z) {
                trace->normal[0] = eq[0]; trace->normal[1] = eq[1]; trace->normal[2] = 0.0f;
                trace->walkable = 0;
                trace->fraction = 0.0f;
                if (off_len_sq < tw->radius * tw->radius) trace->start_solid = 1;
            }
            return;
        }
        float disc = delta_dot_off * delta_dot_off - tw->delta_len_sq * c;
        if (disc < 0.0f) return;
        t = (-delta_dot_off - sqrtf(disc)) / tw->delta_len_sq;
        if (trace->fraction <= t || t <= 0.0f) return;
        end = v_mad(v3(tw->start), t, v3(tw->delta));
        s = s < 0.0f ? 0.0f : border->length;
    } else if (t < 0.0f) {
        t = 0.0f;
    }

    float edge_z = s * border->z_slope + border->z_base - end.v[2];
    if (edge_z <= tw->offset_z) {
        if (edge_z >= -tw->offset_z) {
            trace->fraction = t;
            trace->walkable = 0;
            trace->normal[0] = eq[0]; trace->normal[1] = eq[1]; trace->normal[2] = 0.0f;
        } else if (edge_z > -tw->offset_z - tw->radius) {
            trace_sphere_border(tw, border, -tw->offset_z, trace);
        }
    } else if (edge_z < tw->offset_z + tw->radius) {
        trace_sphere_border(tw, border, tw->offset_z, trace);
    }
}

static void trace_point_triangle(const Clp *c, const Tw *tw, uint32_t tri, ClpTrace *trace)
{
    V3 tv[3];
    tri_verts(c, tri, tv);
    V3 v0 = tv[0], v1 = tv[1], v2 = tv[2];
    V3 delta = v3(tw->delta);
    V3 v0_v1 = v_sub(v0, v1), v0_v2 = v_sub(v0, v2);
    V3 n = v_cross(v0_v2, v0_v1);
    float proj = v_dot(delta, n);
    if (proj >= 0.0f) return;
    V3 v0_start = v_sub(v0, v3(tw->start));
    float t = v_dot(v0_start, n);
    if (t > 0.0f || t <= trace->fraction * proj) return;
    V3 plane = v_cross(delta, v0_start);
    float v = v_dot(plane, v0_v1);
    if (v > 0.0f || proj > v) return;
    float neg_u = v_dot(plane, v0_v2);
    if (neg_u < 0.0f || proj > v - neg_u) return;
    trace->walkable = 0;
    V3 nn = v_normalize(n, NULL);
    memcpy(trace->normal, nn.v, sizeof nn.v);
    trace->fraction = t / proj;
}

static void trace_capsule_triangle(const Clp *c, const Tw *tw, uint32_t tri, ClpTrace *trace)
{
    V3 tv[3];
    tri_verts(c, tri, tv);
    V3 v0 = tv[0], v1 = tv[1], v2 = tv[2];
    V3 delta = v3(tw->delta);
    V3 v0_v1 = v_sub(v0, v1), v0_v2 = v_sub(v0, v2);
    V3 scaled_normal = v_cross(v0_v2, v0_v1);
    float proj = v_dot(delta, scaled_normal);
    if (proj >= 0.0f) return;
    float area2;
    V3 normal = v_normalize(scaled_normal, &area2);
    V3 sphere_start = v3(tw->start);
    sphere_start.v[2] -= normal.v[2] < 0.0f ? -tw->offset_z : tw->offset_z;
    V3 shifted = v_mad(sphere_start, -tw->radius, normal);
    float hit_dist = v_dot(v_sub(shifted, v0), normal);
    V3 start_v0;
    float hit_frac;
    int start_solid;
    if (hit_dist >= 0.0f) {
        hit_frac = -((hit_dist - TR_EPS) / proj) * area2;
        if (trace->fraction <= hit_frac) return;
        start_v0 = v_sub(shifted, v0);
        start_solid = 0;
    } else {
        start_v0 = v_sub(sphere_start, v0);
        float start_dist = v_dot(start_v0, normal);
        if (tw->radius * tw->radius <= start_dist * start_dist) return;
        start_v0 = v_mad(start_v0, -start_dist, normal);
        hit_frac = 0.0f;
        start_solid = 1;
    }
    V3 plane = v_cross(delta, start_v0);
    int missed_edge = 0, walkable = 1, has_vertex = 0;
    V3 vertex = { { 0.0f, 0.0f, 0.0f } };

    float neg_v = v_dot(plane, v0_v1);
    if (neg_v < 0.0f) {
        missed_edge = 1;
        Edge e = trace_sphere_edge(tw, sphere_start, v0, v0_v1, trace);
        if (e == EDGE_HITS) { trace->walkable = (uint8_t)edge_walkable(c, 3u * tri + 2u); return; }
        if (e != EDGE_MISSES) {
            vertex = e == EDGE_MAY_HIT_V0 ? v0 : v1; has_vertex = 1;
            walkable &= edge_walkable(c, 3u * tri + 2u);
        }
    }
    float u = v_dot(plane, v0_v2);
    if (u > 0.0f) {
        missed_edge = 1;
        Edge e = trace_sphere_edge(tw, sphere_start, v0, v0_v2, trace);
        if (e == EDGE_HITS) { trace->walkable = (uint8_t)edge_walkable(c, 3u * tri + 1u); return; }
        if (e != EDGE_MISSES) {
            vertex = e == EDGE_MAY_HIT_V0 ? v0 : v2; has_vertex = 1;
            walkable &= edge_walkable(c, 3u * tri + 1u);
        }
    }
    if (proj > u - neg_v) {
        missed_edge = 1;
        V3 v1_v2 = v_sub(v1, v2);
        Edge e = trace_sphere_edge(tw, sphere_start, v1, v1_v2, trace);
        if (e == EDGE_HITS) { trace->walkable = (uint8_t)edge_walkable(c, 3u * tri); return; }
        if (e != EDGE_MISSES) {
            vertex = e == EDGE_MAY_HIT_V0 ? v1 : v2; has_vertex = 1;
            walkable &= edge_walkable(c, 3u * tri);
        }
    }
    if (missed_edge) {
        if (has_vertex) trace_sphere_vertex(tw, walkable, sphere_start, vertex, trace);
    } else {
        memcpy(trace->normal, normal.v, sizeof normal.v);
        trace->walkable = 0;
        trace->fraction = hit_frac > 0.0f ? hit_frac : 0.0f;
        trace->start_solid = (uint8_t)start_solid;
    }
}

static void trace_aabb_r(const Clp *c, Tw *tw, uint32_t tree, ClpTrace *trace)
{
    const ClpAabbTree *t = &c->aabb_trees[tree];
    if (cull_box(tw, v3(t->origin), v3(t->half))) return;
    if (t->child_count > 0) {
        for (uint32_t k = 0; k < t->child_count; k++) trace_aabb_r(c, tw, (uint32_t)t->index + k, trace);
        return;
    }
    const ClpPartition *part = &c->partitions[t->index];
    uint32_t first = (uint32_t)part->first_tri;
    if (tw->is_point) {
        for (uint32_t tri = first; tri < first + part->tri_count; tri++) {
            trace_point_triangle(c, tw, tri, trace);
            if (tw->any_hit && trace->fraction < 1.0f) {
                if (tw->hit == CLP_NO_HINT) tw->hit = SIGHT_TRI | tri;
                trace->fraction = 0.0f;
                break;
            }
        }
        return;
    }
    for (uint32_t tri = first; tri < first + part->tri_count; tri++) trace_capsule_triangle(c, tw, tri, trace);
    if ((tw->delta[0] != 0.0f || tw->delta[1] != 0.0f) && tw->offset_z != 0.0f) {
        uint32_t b0 = part->borders == CLP_NONE ? 0 : part->borders;
        for (uint32_t b = 0; b < part->border_count; b++) trace_capsule_border(tw, &c->borders[b0 + b], trace);
    }
}

static void trace_aabb_tree(const Clp *c, Tw *tw, uint32_t tree, ClpTrace *trace)
{
    clp_stat[3]++;
    const ClpAabbTree *t = &c->aabb_trees[tree];
    if (t->material >= c->n_materials) return;
    const ClpMaterial *material = &c->materials[t->material];
    if ((material->content_flags & tw->contents) == 0) return;
    float old = trace->fraction;
    trace_aabb_r(c, tw, tree, trace);
    if (old > trace->fraction) {
        trace->surface_flags = material->surface_flags;
        trace->contents = material->content_flags;
        trace->material = t->material;
    }
}

static float closest_vec_len_sq(V3 d) { return v_len_sq(d); }

static V3 closest_point_on_triangle(V3 p, V3 a, V3 b, V3 c)
{
    V3 ab = v_sub(b, a), ac = v_sub(c, a), ap = v_sub(p, a);
    float d1 = v_dot(ab, ap), d2 = v_dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return a;
    V3 bp = v_sub(p, b);
    float d3 = v_dot(ab, bp), d4 = v_dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return v_mad(a, d1 / (d1 - d3), ab);
    V3 cp = v_sub(p, c);
    float d5 = v_dot(ab, cp), d6 = v_dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return v_mad(a, d2 / (d2 - d6), ac);
    float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f) {
        float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return v_mad(b, w, v_sub(c, b));
    }
    float denom = 1.0f / (va + vb + vc);
    return v_mad(v_mad(a, vb * denom, ab), vc * denom, ac);
}

static float dist_sq_point_triangle(V3 p, V3 a, V3 b, V3 c)
{
    return closest_vec_len_sq(v_sub(closest_point_on_triangle(p, a, b, c), p));
}

static int point_in_triangle(V3 p, V3 a, V3 b, V3 c, V3 n)
{
    return v_dot(v_cross(v_sub(b, a), v_sub(p, a)), n) >= 0.0f && v_dot(v_cross(v_sub(c, b), v_sub(p, b)), n) >= 0.0f &&
           v_dot(v_cross(v_sub(a, c), v_sub(p, c)), n) >= 0.0f;
}

static float dist_sq_segments(V3 s0, V3 d0, V3 s1, V3 d1)
{
    V3 r = v_sub(s0, s1);
    float a = v_dot(d0, d0), e = v_dot(d1, d1), f = v_dot(d1, r);
    float t, u;
    if (a <= 1e-12f && e <= 1e-12f) return v_dot(r, r);
    if (a <= 1e-12f) {
        t = 0.0f;
        u = clampf(f / e, 0.0f, 1.0f);
    } else {
        float cc = v_dot(d0, r);
        if (e <= 1e-12f) {
            u = 0.0f;
            t = clampf(-cc / a, 0.0f, 1.0f);
        } else {
            float b = v_dot(d0, d1);
            float denom = a * e - b * b;
            float tt = denom > 1e-12f ? clampf((b * f - cc * e) / denom, 0.0f, 1.0f) : 0.0f;
            float uu = (b * tt + f) / e;
            if (uu < 0.0f) { uu = 0.0f; tt = clampf(-cc / a, 0.0f, 1.0f); }
            else if (uu > 1.0f) { uu = 1.0f; tt = clampf((b - cc) / a, 0.0f, 1.0f); }
            t = tt;
            u = uu;
        }
    }
    return v_len_sq(v_sub(v_mad(s0, t, d0), v_mad(s1, u, d1)));
}

static float dist_sq_segment_triangle(V3 p0, V3 p1, V3 a, V3 b, V3 c)
{
    V3 n = v_cross(v_sub(b, a), v_sub(c, a));
    float d0 = v_dot(v_sub(p0, a), n), d1 = v_dot(v_sub(p1, a), n);
    if (d0 * d1 < 0.0f) {
        V3 hit = v_mad(p0, d0 / (d0 - d1), v_sub(p1, p0));
        if (v_len_sq(v_sub(closest_point_on_triangle(hit, a, b, c), hit)) == 0.0f || point_in_triangle(hit, a, b, c, n)) return 0.0f;
    }
    float d_a = dist_sq_point_triangle(p0, a, b, c), d_b = dist_sq_point_triangle(p1, a, b, c);
    float best = d_a < d_b ? d_a : d_b;
    V3 e0s[3] = { a, a, b }, e1s[3] = { b, c, c };
    for (int i = 0; i < 3; i++) {
        float d = dist_sq_segments(p0, v_sub(p1, p0), e0s[i], v_sub(e1s[i], e0s[i]));
        if (d < best) best = d;
    }
    return best;
}

static void test_aabb_r(const Clp *c, const Tw *tw, uint32_t tree, ClpTrace *trace)
{
    const ClpAabbTree *t = &c->aabb_trees[tree];
    if (cull_box(tw, v3(t->origin), v3(t->half))) return;
    if (t->child_count > 0) {
        for (uint32_t k = 0; k < t->child_count; k++) {
            test_aabb_r(c, tw, (uint32_t)t->index + k, trace);
            if (trace->start_solid) break;
        }
        return;
    }
    const ClpPartition *part = &c->partitions[t->index];
    uint32_t first = (uint32_t)part->first_tri;
    for (uint32_t tri = first; tri < first + part->tri_count; tri++) {
        V3 tv[3];
        tri_verts(c, tri, tv);
        int hit;
        V3 st = v3(tw->start);
        if (tw->offset_z == 0.0f) {
            hit = dist_sq_point_triangle(st, tv[0], tv[1], tv[2]) < tw->radius * tw->radius;
        } else {
            V3 up = { { 0.0f, 0.0f, tw->offset_z } };
            V3 top = v_add(st, up), bottom = v_sub(st, up);
            hit = dist_sq_segment_triangle(top, bottom, tv[0], tv[1], tv[2]) < tw->radius * tw->radius;
        }
        if (hit) { trace->fraction = 0.0f; trace->start_solid = 1; trace->all_solid = 1; }
        if (trace->start_solid) break;
    }
}

static void mesh_test_leaf(const Clp *c, const Tw *tw, const ClpLeaf *leaf, ClpTrace *trace)
{
    uint32_t first = leaf->first_aabb;
    for (uint32_t k = 0; k < leaf->aabb_count; k++) {
        const ClpAabbTree *tree = &c->aabb_trees[first + k];
        if (tree->material >= c->n_materials) continue;
        const ClpMaterial *material = &c->materials[tree->material];
        if ((material->content_flags & tw->contents) == 0) continue;
        test_aabb_r(c, tw, first + k, trace);
        if (trace->all_solid) {
            trace->surface_flags = material->surface_flags;
            trace->contents = material->content_flags;
            trace->material = tree->material;
            return;
        }
    }
}

typedef enum { LEAD_NONE, LEAD_AXIAL, LEAD_SIDE } LeadKind;

static void trace_brush(const Clp *c, const Tw *tw, const ClpBrush *brush, ClpTrace *trace)
{
    clp_stat[2]++;
    float enter = 0.0f, leave = trace->fraction;
    int all_solid = 1;
    LeadKind lead = LEAD_NONE;
    int lead_axis = 0, lead_index = 0;
    float lead_sign = 0.0f;
    uint32_t lead_side = 0;

    for (int index = 0; index < 2; index++) {
        float sign = index == 0 ? -1.0f : 1.0f;
        const float *bounds = index == 0 ? brush->mins : brush->maxs;
        for (int j = 0; j < 3; j++) {
            float d1 = (tw->start[j] - bounds[j]) * sign - tw->radius_offset[j];
            float d2 = (tw->end[j] - bounds[j]) * sign - tw->radius_offset[j];
            if (d1 <= 0.0f) {
                if (d2 > 0.0f) {
                    float f = d1 * tw->inv_delta[j] * sign;
                    if (enter >= f) return;
                    all_solid = 0;
                    if (f < leave) leave = f;
                }
            } else {
                if (fminf2(d1, TR_EPS) <= d2) return;
                float f = (d1 - TR_EPS) * tw->inv_delta[j] * sign;
                if (leave <= f) return;
                if (d2 > 0.0f) all_solid = 0;
                if (enter >= f) {
                    if (lead != LEAD_NONE) continue;
                } else {
                    enter = f;
                }
                lead = LEAD_AXIAL; lead_axis = j; lead_sign = sign; lead_index = index;
            }
        }
    }

    uint32_t first = brush->sides == CLP_NONE ? 0 : brush->sides;
    for (uint32_t i = 0; i < brush->num_sides; i++) {
        const ClpBrushSide *bs = &c->brush_sides[first + i];
        float n[3], pd; int kind;
        plane_of(c, bs->plane, n, &pd, &kind);
        float dist = pd + tw->radius + fabsf(tw->offset_z * n[2]);
        float d1 = dot3(tw->start, n) - dist;
        float d2 = dot3(tw->end, n) - dist;
        if (d1 <= 0.0f) {
            if (d2 > 0.0f) {
                float delta = d1 - d2;
                if (d1 > leave * delta) {
                    leave = d1 / delta;
                    if (leave <= enter) return;
                }
                all_solid = 0;
            }
        } else {
            if (fminf2(d1, TR_EPS) <= d2) return;
            if (d2 > 0.0f) all_solid = 0;
            float delta = d1 - d2;
            float f = d1 - TR_EPS;
            if (f <= enter * delta) {
                if (lead == LEAD_NONE) { lead = LEAD_SIDE; lead_side = first + i; }
            } else {
                enter = f / delta;
                if (leave <= enter) return;
                lead = LEAD_SIDE; lead_side = first + i;
            }
        }
    }

    trace->contents = brush->contents;
    float normal[3] = {0.0f, 0.0f, 0.0f};
    uint32_t material;
    if (lead == LEAD_NONE) {
        trace->start_solid = 1;
        if (all_solid) {
            trace->all_solid = 1;
            trace->fraction = 0.0f;
            trace->surface_flags = 0;
        }
        return;
    } else if (lead == LEAD_AXIAL) {
        normal[lead_axis] = lead_sign;
        material = (uint16_t)brush->axial_material[lead_index * 3 + lead_axis];
    } else {
        float pd; int kind;
        plane_of(c, c->brush_sides[lead_side].plane, normal, &pd, &kind);
        material = c->brush_sides[lead_side].material;
    }
    trace->fraction = enter;
    memcpy(trace->normal, normal, sizeof normal);
    if (material < c->n_materials) {
        trace->surface_flags = c->materials[material].surface_flags;
        trace->material = material;
    }
    trace->walkable = 0;
}

static void trace_lb_r(const Clp *c, Tw *tw, uint32_t node, const float p1_in[4], const float p2[4], ClpTrace *trace)
{
    float p1[4];
    memcpy(p1, p1_in, sizeof p1);   /* by value, as in the original: the split below advances the local copy */
    for (;;) {
        clp_stat[1]++;
        const ClpLbNode *n = &c->lb_nodes[node];
        if ((tw->contents & n->contents) == 0) return;
        if (n->kind == 1) {
            if (n->count > 0) {
                for (uint32_t k = 0; k < (uint32_t)n->count; k++) {
                    uint32_t bi = c->lb_list[n->a.u + k];
                    if (bi >= c->n_brushes) continue;
                    const ClpBrush *brush = &c->brushes[bi];
                    if (tw->contents & brush->contents) {
                        trace_brush(c, tw, brush, trace);
                        if (tw->any_hit && trace->fraction < 1.0f) {
                            if (tw->hit == CLP_NO_HINT && trace->fraction > 0.0f) tw->hit = bi;
                            trace->fraction = 0.0f;
                            return;
                        }
                    }
                }
            }
            return;
        }
        if (n->count < 0) trace_lb_r(c, tw, node + 1, p1, p2, trace);
        int axis = n->axis < 0 ? 0 : (n->axis > 2 ? 2 : n->axis);
        float t1 = p1[axis] - n->a.f;
        float t2 = p2[axis] - n->a.f;
        float offset = tw->size[axis] + TR_EPS - n->b.f;
        float tmin = fminf2(t1, t2), tmax = t1 > t2 ? t1 : t2;
        if (offset <= tmin) {
            if (tmax <= -offset) return;
            node += n->c[0];
        } else if (tmax > -offset) {
            if (p1[3] >= trace->fraction) return;
            Split s = split_seg(t1, t2, offset);
            float mid[4];
            lerp4(mid, p1, p2, s.near_end);
            trace_lb_r(c, tw, node + n->c[s.side], p1, mid, trace);
            float np[4];
            lerp4(np, p1, p2, s.far_start);
            memcpy(p1, np, sizeof np);
            node += n->c[1 - s.side];
        } else {
            node += n->c[1];
        }
    }
}

static int trace_leaf_brush_nodes(const Clp *c, Tw *tw, const ClpLeaf *leaf, ClpTrace *trace)
{
    if (leaf->leaf_brush_node <= 0) return 0;
    float lo[3], hi[3];
    for (int i = 0; i < 3; i++) { lo[i] = leaf->mins[i] - tw->size[i]; hi[i] = leaf->maxs[i] + tw->size[i]; }
    if (tw_misses_box(tw, lo, hi, trace->fraction)) return 0;
    float p1[4] = {tw->start[0], tw->start[1], tw->start[2], 0.0f};
    float p2[4] = {tw->end[0], tw->end[1], tw->end[2], trace->fraction};
    trace_lb_r(c, tw, (uint32_t)leaf->leaf_brush_node, p1, p2, trace);
    return trace->fraction == 0.0f;
}

static void trace_leaf(const Clp *c, Tw *tw, const ClpLeaf *leaf, ClpTrace *trace)
{
    if (trace->fraction == 0.0f) return;
    if ((tw->contents & leaf->brush_contents) && trace_leaf_brush_nodes(c, tw, leaf, trace)) return;
    if ((tw->contents & leaf->terrain_contents) == 0) return;
    for (uint32_t k = 0; k < leaf->aabb_count; k++) {
        if (trace->fraction == 0.0f) break;
        trace_aabb_tree(c, tw, (uint32_t)leaf->first_aabb + k, trace);
    }
}

static void trace_tree_r(const Clp *c, Tw *tw, int32_t num, const float p1_in[4], const float p2[4], ClpTrace *trace)
{
    float p1[4];
    memcpy(p1, p1_in, sizeof p1);
    while (num >= 0) {
        clp_stat[0]++;
        const ClpNode *node = &c->nodes[num];
        float nn[3], pd; int kind;
        plane_of(c, node->plane, nn, &pd, &kind);
        float t1, t2, offset;
        if (kind >= 3) {
            offset = tw->is_point ? TR_EPS : tw->bounding_radius + TR_EPS;
            t1 = dot3(nn, p1) - pd;
            t2 = dot3(nn, p2) - pd;
        } else {
            t1 = p1[kind] - pd;
            t2 = p2[kind] - pd;
            offset = tw->size[kind] + TR_EPS;
        }
        float tmin = fminf2(t1, t2), tmax = t1 > t2 ? t1 : t2;
        if (offset <= tmin) {
            num = node->children[0];
        } else if (tmax <= -offset) {
            num = node->children[1];
        } else {
            if (p1[3] >= trace->fraction) return;
            Split s = split_seg(t1, t2, offset);
            float mid[4];
            lerp4(mid, p1, p2, s.near_end);
            trace_tree_r(c, tw, node->children[s.side], p1, mid, trace);
            float np[4];
            lerp4(np, p1, p2, s.far_start);
            memcpy(p1, np, sizeof np);
            num = node->children[1 - s.side];
        }
    }
    trace_leaf(c, tw, &c->leafs[-1 - num], trace);
}

/* ---- position test (start == end) ---- */

static int box_on_plane_side(const float mins[3], const float maxs[3], const float n[3], float dist, int kind)
{
    float lo, hi;
    if (kind < 3) { lo = mins[kind]; hi = maxs[kind]; }
    else {
        lo = 0.0f; hi = 0.0f;
        for (int i = 0; i < 3; i++) {
            if (n[i] >= 0.0f) { lo += n[i] * mins[i]; hi += n[i] * maxs[i]; }
            else { lo += n[i] * maxs[i]; hi += n[i] * mins[i]; }
        }
    }
    if (lo >= dist) return 0;   /* front */
    if (hi < dist) return 1;    /* back */
    return 2;                   /* both */
}

typedef struct { const float *mins, *maxs; uint16_t *out; uint32_t cap, count; } LeafList;

static void box_leafnums_r(const Clp *c, LeafList *ll, int32_t num)
{
    while (num >= 0) {
        const ClpNode *node = &c->nodes[num];
        float nn[3], pd; int kind;
        plane_of(c, node->plane, nn, &pd, &kind);
        int side = box_on_plane_side(ll->mins, ll->maxs, nn, pd, kind);
        if (side == 0) num = node->children[0];
        else if (side == 1) num = node->children[1];
        else { box_leafnums_r(c, ll, node->children[0]); num = node->children[1]; }
    }
    if (ll->count < ll->cap) ll->out[ll->count++] = (uint16_t)(-1 - num);
}

static void test_box_in_brush(const Clp *c, const Tw *tw, const ClpBrush *brush, ClpTrace *trace)
{
    const float *lo = tw->bounds[0], *hi = tw->bounds[1];
    if (!(brush->maxs[0] > lo[0] && brush->maxs[1] > lo[1] && brush->maxs[2] > lo[2] &&
          brush->mins[0] < hi[0] && brush->mins[1] < hi[1] && brush->mins[2] < hi[2]))
        return;
    uint32_t first = brush->sides == CLP_NONE ? 0 : brush->sides;
    for (uint32_t i = 0; i < brush->num_sides; i++) {
        float n[3], pd; int kind;
        plane_of(c, c->brush_sides[first + i].plane, n, &pd, &kind);
        float dist = pd + tw->radius + fabsf(tw->offset_z * n[2]);
        if (dot3(tw->start, n) - dist > 0.0f) return;
    }
    trace->start_solid = 1;
    trace->all_solid = 1;
    trace->fraction = 0.0f;
    trace->contents = brush->contents;
    trace->surface_flags = 0;
}

static void test_lb_r(const Clp *c, const Tw *tw, uint32_t node, ClpTrace *trace)
{
    for (;;) {
        const ClpLbNode *n = &c->lb_nodes[node];
        if ((tw->contents & n->contents) == 0) return;
        if (n->kind == 1) {
            if (n->count > 0) {
                for (uint32_t k = 0; k < (uint32_t)n->count; k++) {
                    uint32_t bi = c->lb_list[n->a.u + k];
                    if (bi >= c->n_brushes) continue;
                    const ClpBrush *brush = &c->brushes[bi];
                    if (tw->contents & brush->contents) {
                        test_box_in_brush(c, tw, brush, trace);
                        if (trace->all_solid) break;
                    }
                }
            }
            return;
        }
        if (n->count < 0) {
            test_lb_r(c, tw, node + 1, trace);
            if (trace->all_solid) return;
        }
        int axis = n->axis < 0 ? 0 : (n->axis > 2 ? 2 : n->axis);
        if (n->a.f >= tw->bounds[0][axis]) {
            if (n->a.f <= tw->bounds[1][axis]) {
                test_lb_r(c, tw, node + n->c[0], trace);
                if (trace->all_solid) return;
            }
            node += n->c[1];
        } else {
            node += n->c[0];
        }
    }
}

static void position_test(const Clp *c, const Tw *tw, ClpTrace *trace)
{
    if (trace->all_solid || c->n_nodes == 0) return;
    float lo[3], hi[3];
    for (int i = 0; i < 3; i++) { lo[i] = tw->start[i] - tw->size[i] - 1.0f; hi[i] = tw->start[i] + tw->size[i] + 1.0f; }
    uint16_t leafs[MAX_TEST_LEAFS];
    LeafList ll = { lo, hi, leafs, MAX_TEST_LEAFS, 0 };
    box_leafnums_r(c, &ll, 0);
    for (uint32_t k = 0; k < ll.count; k++) {
        if (trace->all_solid) break;
        const ClpLeaf *leaf = &c->leafs[leafs[k]];
        if ((tw->contents & leaf->brush_contents) && leaf->leaf_brush_node > 0) {
            int out = 0;
            for (int i = 0; i < 3; i++)
                if (leaf->mins[i] >= tw->bounds[1][i] || leaf->maxs[i] <= tw->bounds[0][i]) { out = 1; break; }
            if (!out) {
                test_lb_r(c, tw, (uint32_t)leaf->leaf_brush_node, trace);
                if (trace->all_solid) continue;   /* test_leaf_brush_nodes returned true: the leaf is done */
            }
        }
        if (tw->contents & leaf->terrain_contents) mesh_test_leaf(c, tw, leaf, trace);
    }
}

void clp_box_trace(const Clp *c, ClpTrace *trace, const float start[3], const float end[3], const float mins[3], const float maxs[3], int32_t mask)
{
    clp_trace_init(trace);
    if (c->n_nodes == 0) return;
    Tw tw;
    tw_init(&tw, start, end, mins, maxs, mask);
    if (start[0] == end[0] && start[1] == end[1] && start[2] == end[2]) {
        position_test(c, &tw, trace);
    } else {
        float p1[4] = {tw.start[0], tw.start[1], tw.start[2], 0.0f};
        float p2[4] = {tw.end[0], tw.end[1], tw.end[2], trace->fraction};
        trace_tree_r(c, &tw, 0, p1, p2, trace);
    }
    if (!trace->walkable && !trace->start_solid)
        trace->walkable = trace->normal[2] >= WALKABLE_NORMAL_Z;
}

/* ---- sight lines ---- */

static int brush_contains(const Clp *c, const ClpBrush *brush, const float p[3])
{
    for (int i = 0; i < 3; i++)
        if (p[i] < brush->mins[i] || p[i] > brush->maxs[i]) return 0;
    const uint32_t first = brush->sides == CLP_NONE ? 0 : brush->sides;
    for (uint32_t i = 0; i < brush->num_sides; i++) {
        float n[3], pd; int kind;
        plane_of(c, c->brush_sides[first + i].plane, n, &pd, &kind);
        if (dot3(p, n) - pd > 0.0f) return 0;
    }
    return 1;
}

/* Not asked of the tree: a few brushes reach past the leaves that list them, and the whole trace finds those from
 * further along the line. So the brushes near the eye are gathered from the whole list, again only when it has moved. */
#define SIGHT_REACH 32.0f

/* Marks the brushes the world tree lists. The list of all brushes also has those of the submodels (triggers,
 * doors), which no trace of the world sees. */
static void mark_world(const Clp *c, uint32_t node, uint8_t *bits)
{
    for (;;) {
        const ClpLbNode *n = &c->lb_nodes[node];
        if (n->kind == 1) {
            for (int k = 0; k < n->count; k++) {
                const uint32_t bi = c->lb_list[n->a.u + (uint32_t)k];
                if (bi < c->n_brushes && bi < SIGHT_BRUSHES) bits[bi >> 3] |= (uint8_t)(1u << (bi & 7u));
            }
            return;
        }
        if (n->count < 0) mark_world(c, node + 1, bits);
        mark_world(c, node + n->c[0], bits);
        node += n->c[1];
    }
}

int clp_sight_clear(const Clp *c, ClpSight *s, const float p[3], int32_t mask)
{
    if (s->brushes != c->brushes) {   /* once a map */
        memset(s->world, 0, sizeof s->world);
        for (uint32_t i = 0; i < c->n_leafs; i++)
            if (c->leafs[i].leaf_brush_node > 0) mark_world(c, (uint32_t)c->leafs[i].leaf_brush_node, s->world);
        /* A plain box round most spawns is the one round the whole level: players stand inside it, so it is not solid.
         * Only leaves outside the level list it, which lines inside never reach. */
        for (uint32_t i = 0; i < c->n_brushes && i < SIGHT_BRUSHES; i++) {
            if (c->brushes[i].num_sides) continue;
            uint32_t in = 0;
            for (uint32_t k = 0; k < c->n_spawns; k++) in += (uint32_t)brush_contains(c, &c->brushes[i], c->spawns[k].origin);
            if (in * 2u > c->n_spawns) s->world[i >> 3] &= (uint8_t)~(1u << (i & 7u));
        }
    }
    if (s->brushes != c->brushes || s->mask != mask || fabsf(p[0] - s->at[0]) > SIGHT_REACH || fabsf(p[1] - s->at[1]) > SIGHT_REACH ||
        fabsf(p[2] - s->at[2]) > SIGHT_REACH) {
        s->brushes = c->brushes;
        s->mask = mask;
        s->n = 0;
        for (int a = 0; a < 3; a++) s->at[a] = p[a];
        for (uint32_t i = 0; i < c->n_brushes && i < SIGHT_BRUSHES && s->n <= CLP_SIGHT_NEAR; i++) {
            const ClpBrush *b = &c->brushes[i];
            if (!(s->world[i >> 3] & (1u << (i & 7u))) || !(mask & b->contents) || b->mins[0] > p[0] + SIGHT_REACH || b->maxs[0] < p[0] - SIGHT_REACH ||
                b->mins[1] > p[1] + SIGHT_REACH || b->maxs[1] < p[1] - SIGHT_REACH ||
                b->mins[2] > p[2] + SIGHT_REACH || b->maxs[2] < p[2] - SIGHT_REACH) continue;
            if (s->n < CLP_SIGHT_NEAR) s->list[s->n] = (uint16_t)i;
            s->n++;
        }
    }
    if (s->n > CLP_SIGHT_NEAR) return 0;   /* too many to hold: the whole traces are run from here */
    for (unsigned i = 0; i < s->n; i++)
        if (brush_contains(c, &c->brushes[s->list[i]], p)) return 0;
    return 1;
}

int clp_sight_blocked(const Clp *c, const float start[3], const float end[3], int32_t mask, int clear, uint32_t *hint, unsigned *walked)
{
    static const float zero[3] = { 0.0f, 0.0f, 0.0f };
    ClpTrace trace;
    clp_trace_init(&trace);
    if (c->n_nodes == 0) return 0;
    Tw tw;
    tw_init(&tw, start, end, zero, zero, mask);
    if (!clear || (start[0] == end[0] && start[1] == end[1] && start[2] == end[2])) {   /* the rare cases: the whole trace */
        if (walked) ++*walked;
        clp_box_trace(c, &trace, start, end, zero, zero, mask);
        return trace.fraction < 1.0f && !trace.start_solid;
    }
    if (hint && *hint != CLP_NO_HINT) {
        const uint32_t h = *hint;
        if (!(h & SIGHT_TRI)) {
            if (h < c->n_brushes && (mask & c->brushes[h].contents)) trace_brush(c, &tw, &c->brushes[h], &trace);
        } else if (3u * (h & ~SIGHT_TRI) + 2u < c->n_tri_indices) {
            trace_point_triangle(c, &tw, h & ~SIGHT_TRI, &trace);
        }
        /* fraction 0 would be a hit within the start's epsilon, which the walk may order differently */
        if (trace.fraction < 1.0f && trace.fraction > 0.0f) return 1;
        clp_trace_init(&trace);
    }
    if (walked) ++*walked;
    tw.any_hit = 1;
    float p1[4] = { tw.start[0], tw.start[1], tw.start[2], 0.0f };
    float p2[4] = { tw.end[0], tw.end[1], tw.end[2], 1.0f };
    trace_tree_r(c, &tw, 0, p1, p2, &trace);
    if (hint) *hint = tw.hit;
    return trace.fraction < 1.0f;
}
