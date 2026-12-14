/* SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/scene.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gsInline.h>
#include <dmaKit.h>

#include "core/common.h"
#include "memory/arena.h"
#include "platform/gfx.h"
#include "debug/perf.h"
#include "debug/bench.h"
#include "renderer/vis_sort.h"
#include "renderer/world_clip.h"
#include "renderer/vu1.h"
#include "core/look.h"
#include "renderer/vu1_world.h"

#define ROOM_HALF 16.0f
#define ROOM_H 5.0f
#define TILE 2.0f
#define EYE_H 1.7f
#define NEAR_Z WORLD_NEAR_Z
#define FAR_Z 400.0f
/* 16-bit depth buffer (restored to the state before the 24-bit experiment). */
#define ZMAX 65000.0f   /* 16-bit depth, as before the 24-bit experiment */
#define ZOFF 16
#define HFOV_DEG 65.0f   /* CoD4's default horizontal FOV, 4:3 */
static float g_hfov_deg = HFOV_DEG;   /* the current horizontal FOV: narrowed while aiming down sights */
static float g_zoom = 1.0f;   /* magnification against the unzoomed view: detail limits stretch with it */
void scene_set_fov(float deg)
{
    g_hfov_deg = deg < 5.0f ? 5.0f : (deg > 90.0f ? 90.0f : deg);
    g_zoom = tanf(HFOV_DEG * 0.0087266463f) / tanf(g_hfov_deg * 0.0087266463f);
    if (g_zoom < 1.0f) g_zoom = 1.0f;
}
#define PLAYER_R 0.4f
#define WALK_SPEED 5.0f
#define MAX_POLY WORLD_CLIP_CAP

enum { TEX_FLOOR, TEX_WALL, TEX_CRATE, TEX_COUNT };

typedef struct { float x, y, z; } V3;
typedef struct { V3 v[4]; V3 n; uint8_t tex; } Quad;
typedef struct { float minx, minz, maxx, maxz; } Box2;

static GSTEXTURE g_tex[TEX_COUNT];
static Quad *g_quads;
static unsigned g_nquads, g_quad_cap;
static Box2 g_boxes[8];
static unsigned g_nboxes;
static unsigned g_vram_tex;
static const Rms *g_rms;   /* world mesh mode when non-NULL; see the world section below */
static void world_tick(Camera *c, const PadState *pad, float dt);

/* ------------------------------------------------------------------ texture synthesis */

static uint32_t rgba32(int r, int g, int b)
{
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | (0x80u << 24);   /* alpha 0x80 = opaque on the GS */
}

static void make_tex(GSGLOBAL *gs, GSTEXTURE *t, Arena *a, int kind)
{
    const int N = 64;
    u32 *px = (u32 *)arena_alloc(a, (size_t)N * N * 4, 64);
    t->Width = N;
    t->Height = N;
    t->PSM = GS_PSM_CT32;
    t->Filter = GS_FILTER_NEAREST;
    t->Mem = px;
    t->Clut = NULL;
    t->TBW = (N + 63) / 64;
    if (!px)
        return;

    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            int r, g, b;
            int noise = (int)((((unsigned)x * 73856093u) ^ ((unsigned)y * 19349663u)) >> 3) & 7;
            if (kind == TEX_FLOOR) {   /* concrete slabs */
                int edge = (x % 32 == 0 || y % 32 == 0);
                int v = edge ? 40 : 110 + noise * 2 + (((x / 32) + (y / 32)) & 1) * 14;
                r = v; g = v; b = v - 6;
            } else if (kind == TEX_WALL) {   /* brick */
                int row = y / 8, off = (row & 1) ? 8 : 0;
                int mortar = (y % 8 == 0) || ((x + off) % 16 == 0);
                r = mortar ? 150 : 150 + noise * 3; g = mortar ? 140 : 70 + noise * 2; b = mortar ? 130 : 55;
            } else {   /* corrugated container */
                int rib = (x % 8) < 4;
                int base = rib ? 200 : 150;
                r = base - 70 + noise; g = base - 130 + noise; b = base - 150 + noise;
                if (r < 0) r = 0;
                if (g < 0) g = 0;
                if (b < 0) b = 0;
                if (y < 2 || y >= N - 2) { r = 40; g = 40; b = 44; }
            }
            px[y * N + x] = rgba32(r, g, b);
        }
    }

    t->Vram = gsKit_vram_alloc(gs, gsKit_texture_size(N, N, GS_PSM_CT32), GSKIT_ALLOC_USERBUFFER);
    g_vram_tex += gsKit_texture_size(N, N, GS_PSM_CT32);
    gsKit_texture_upload(gs, t);
}

/* ------------------------------------------------------------------ geometry */

static void add_tiled(V3 o, V3 du, V3 dv, float lu, float lv, V3 n, int tex)
{
    /* Quad spanning o + s*du + t*dv for s in [0,lu], t in [0,lv]; du/dv are unit vectors. */
    int nu = (int)ceilf(lu / TILE - 0.001f), nv = (int)ceilf(lv / TILE - 0.001f);
    for (int j = 0; j < nv; j++) {
        for (int i = 0; i < nu; i++) {
            if (g_nquads >= g_quad_cap)
                return;
            float s0 = i * TILE, s1 = fminf(lu, (i + 1) * TILE);
            float t0 = j * TILE, t1 = fminf(lv, (j + 1) * TILE);
            Quad *q = &g_quads[g_nquads++];
            V3 p[4] = { {s0, t0, 0}, {s1, t0, 0}, {s1, t1, 0}, {s0, t1, 0} };
            for (int k = 0; k < 4; k++) {
                q->v[k].x = o.x + du.x * p[k].x + dv.x * p[k].y;
                q->v[k].y = o.y + du.y * p[k].x + dv.y * p[k].y;
                q->v[k].z = o.z + du.z * p[k].x + dv.z * p[k].y;
            }
            q->n = n;
            q->tex = (uint8_t)tex;
        }
    }
}

static void add_box(float cx, float cz, float sx, float sy, float sz, int tex)
{
    float x0 = cx - sx / 2, x1 = cx + sx / 2, z0 = cz - sz / 2, z1 = cz + sz / 2;
    V3 X = {1, 0, 0}, Y = {0, 1, 0}, Z = {0, 0, 1};
    add_tiled((V3){x0, 0, z0}, X, Y, sx, sy, (V3){0, 0, -1}, tex);   /* -Z face */
    add_tiled((V3){x0, 0, z1}, X, Y, sx, sy, (V3){0, 0, 1}, tex);    /* +Z face */
    add_tiled((V3){x0, 0, z0}, Z, Y, sz, sy, (V3){-1, 0, 0}, tex);   /* -X face */
    add_tiled((V3){x1, 0, z0}, Z, Y, sz, sy, (V3){1, 0, 0}, tex);    /* +X face */
    add_tiled((V3){x0, sy, z0}, X, Z, sx, sz, (V3){0, 1, 0}, tex);   /* top */
    if (g_nboxes < 8)
        g_boxes[g_nboxes++] = (Box2){x0, z0, x1, z1};
}

static void build_level(void)
{
    V3 X = {1, 0, 0}, Y = {0, 1, 0}, Z = {0, 0, 1};
    float s = ROOM_HALF * 2;
    add_tiled((V3){-ROOM_HALF, 0, -ROOM_HALF}, X, Z, s, s, (V3){0, 1, 0}, TEX_FLOOR);      /* floor */
    add_tiled((V3){-ROOM_HALF, ROOM_H, -ROOM_HALF}, X, Z, s, s, (V3){0, -1, 0}, TEX_FLOOR); /* ceiling */
    add_tiled((V3){-ROOM_HALF, 0, -ROOM_HALF}, X, Y, s, ROOM_H, (V3){0, 0, 1}, TEX_WALL);   /* south wall */
    add_tiled((V3){-ROOM_HALF, 0, ROOM_HALF}, X, Y, s, ROOM_H, (V3){0, 0, -1}, TEX_WALL);   /* north wall */
    add_tiled((V3){-ROOM_HALF, 0, -ROOM_HALF}, Z, Y, s, ROOM_H, (V3){1, 0, 0}, TEX_WALL);   /* west wall */
    add_tiled((V3){ROOM_HALF, 0, -ROOM_HALF}, Z, Y, s, ROOM_H, (V3){-1, 0, 0}, TEX_WALL);   /* east wall */
    /* Shipping-container-sized crates, loosely echoing a container yard for navigation tests. */
    add_box(-7.0f, -6.0f, 6.0f, 2.6f, 2.4f, TEX_CRATE);
    add_box(5.5f, -4.0f, 2.4f, 2.6f, 6.0f, TEX_CRATE);
    add_box(-3.0f, 7.0f, 6.0f, 2.6f, 2.4f, TEX_CRATE);
    add_box(8.0f, 8.0f, 2.4f, 2.6f, 6.0f, TEX_CRATE);
    add_box(0.0f, 0.0f, 1.2f, 1.2f, 1.2f, TEX_CRATE);
}

int scene_init(GSGLOBAL *gs, Arena *map_arena, Arena *tex_arena)
{
    g_quad_cap = 1400;
    g_quads = (Quad *)arena_alloc(map_arena, sizeof(Quad) * g_quad_cap, 64);
    if (!g_quads)
        return 0;
    g_nquads = 0;
    g_nboxes = 0;
    g_vram_tex = 0;
    build_level();
    for (int i = 0; i < TEX_COUNT; i++)
        make_tex(gs, &g_tex[i], tex_arena, i);
    printf("scene: %u quads (%u KiB), %u KiB textures in VRAM\n", g_nquads,
           (unsigned)(g_nquads * sizeof(Quad) / 1024), g_vram_tex / 1024);
    return 1;
}

/* ------------------------------------------------------------------ camera / movement */

void scene_camera_init(Camera *c)
{
    c->x = -12.0f; c->y = EYE_H; c->z = -12.0f;
    c->yaw = 0.7f; c->pitch = 0.0f;
}

static void collide(Camera *c)
{
    float lim = ROOM_HALF - PLAYER_R;
    if (c->x < -lim) c->x = -lim;
    if (c->x > lim) c->x = lim;
    if (c->z < -lim) c->z = -lim;
    if (c->z > lim) c->z = lim;
    for (unsigned i = 0; i < g_nboxes; i++) {
        const Box2 *b = &g_boxes[i];
        float minx = b->minx - PLAYER_R, maxx = b->maxx + PLAYER_R;
        float minz = b->minz - PLAYER_R, maxz = b->maxz + PLAYER_R;
        if (c->x > minx && c->x < maxx && c->z > minz && c->z < maxz) {
            float dl = c->x - minx, dr = maxx - c->x, dn = c->z - minz, df = maxz - c->z;
            float m = fminf(fminf(dl, dr), fminf(dn, df));
            if (m == dl) c->x = minx; else if (m == dr) c->x = maxx;
            else if (m == dn) c->z = minz; else c->z = maxz;
        }
    }
}

void scene_tick(Camera *c, const PadState *pad, float dt)
{
    if (g_rms) {
        world_tick(c, pad, dt);
        return;
    }
    c->yaw += pad->rx * 2.4f * dt * 1.5f;
    c->pitch -= pad->ry * 1.8f * dt * 1.5f;
    if (c->pitch > 1.45f) c->pitch = 1.45f;
    if (c->pitch < -1.45f) c->pitch = -1.45f;

    float sy = sinf(c->yaw), cy = cosf(c->yaw);
    float fwd = pad->ly, strafe = pad->lx;
    float speed = WALK_SPEED * ((pad->down & PB_L3) ? 1.5f : 1.0f);
    c->x += (sy * fwd + cy * strafe) * speed * dt;
    c->z += (cy * fwd - sy * strafe) * speed * dt;
    collide(c);
}

/* ------------------------------------------------------------------ CPU triangle pipeline */

typedef struct {
    V3 pos, right, up, fwd;
    float fx, fy, gx, gy;   /* focal lengths (pixels) and guard-band slopes */
    float cx, cy;
} View;

static void view_setup(View *v, const Camera *c)
{
    float sy = sinf(c->yaw), cy = cosf(c->yaw), sp = sinf(c->pitch), cp = cosf(c->pitch);
    v->pos = (V3){c->x, c->y, c->z};
    v->fwd = (V3){sy * cp, sp, cy * cp};
    v->right = (V3){cy, 0, -sy};
    v->up = (V3){-sy * sp, cp, -cy * sp};
    float th = tanf(g_hfov_deg * 0.5f * 3.14159265f / 180.0f);
    v->fx = (SCREEN_W * 0.5f) / th;
    v->fy = (SCREEN_H * 0.5f) / (th * 0.75f);
    v->gx = th * 2.0f;         /* guard band: 2x the visible slope keeps GS coordinates in range */
    v->gy = th * 0.75f * 2.0f;
    v->cx = SCREEN_W * 0.5f;
    v->cy = SCREEN_H * 0.5f;
}

void scene_view(const Camera *c, SceneView *out)
{
    View v;
    view_setup(&v, c);
    const V3 *from[4] = { &v.pos, &v.right, &v.up, &v.fwd };
    float *to[4] = { out->pos, out->right, out->up, out->fwd };
    for (int i = 0; i < 4; i++) { to[i][0] = from[i]->x; to[i][1] = from[i]->y; to[i][2] = from[i]->z; }
    out->fx = v.fx;
    out->fy = v.fy;
    out->near_z = NEAR_Z;
    /* depth_to_z() written out as a + b / d */
    const float k = FAR_Z / (FAR_Z - NEAR_Z);
    out->z_a = ZMAX * (1.0f - k) + (float)ZOFF;
    out->z_b = ZMAX * k * NEAR_Z;
    out->z_min = ZOFF;
}

static int depth_to_z_inv(float inv)
{
    /* Same as depth_to_z(1/inv) without a second division. */
    float t = (FAR_Z / (FAR_Z - NEAR_Z)) * (1.0f - NEAR_Z * inv);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return (int)(ZMAX * (1.0f - t)) + ZOFF;
}

static int depth_to_z(float d)
{
    /* Hyperbolic depth, larger = nearer (ZTST GEQUAL). Keeps 16-bit precision where it matters. */
    float t = (FAR_Z / (FAR_Z - NEAR_Z)) * (1.0f - NEAR_Z / d);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return (int)(ZMAX * (1.0f - t)) + ZOFF;
}

static void draw_poly(GSGLOBAL *gs, const GSTEXTURE *tex, const CV *poly, int n, const View *v, uint64_t col,
                      SceneStats *st)
{
    float sx[MAX_POLY], sy[MAX_POLY];
    int iz[MAX_POLY];
    for (int i = 0; i < n; i++) {
        float inv = 1.0f / poly[i].z;
        sx[i] = v->cx + poly[i].x * inv * v->fx;
        sy[i] = v->cy - poly[i].y * inv * v->fy;
        iz[i] = depth_to_z(poly[i].z);
    }
    for (int i = 1; i + 1 < n; i++) {
        gsKit_prim_triangle_texture_3d(gs, (GSTEXTURE *)tex,
                                       sx[0], sy[0], iz[0], poly[0].u, poly[0].v,
                                       sx[i], sy[i], iz[i], poly[i].u, poly[i].v,
                                       sx[i + 1], sy[i + 1], iz[i + 1], poly[i + 1].u, poly[i + 1].v, col);
        st->draw_tris++;
    }
}

/* ------------------------------------------------------------------ world mesh mode (converter-built RMS data) */

#define WORLD_SCALE 0.0254f      /* CoD4 units are inches; the scene works in metres */
#define EYE_UNITS 60.0f          /* standing eye height above a spawn origin, in inches */
/* Almost all of the world is drawn by the VU1. The EE draws only the triangles that cross the near plane or the guard band (and any
 * material with no texture in VRAM), at a cost of roughly 1200 cycles each (measured under PCSX2 with COP0 Count). */
/* Decals are coplanar with the surface under them: nudge them nearer, and give every blend layer (sort key order) its own step so that
 * layers over the same plane cannot tie or swap with depth rounding. */
#define DECAL_ZBASE 48
#define DECAL_ZSTEP 0
static int decal_zbias(const RmsMaterial *m)
{
    int rank = (int)((m->flags >> RMS_MF_SORT_SHIFT) & 0xFFu) - 9;
    if (rank < 0) rank = 0;
    if (rank > 15) rank = 15;
    return DECAL_ZBASE + DECAL_ZSTEP * rank;
}
#define WORLD_EE_TRIS 2500u   /* triangles a frame the EE may clip and send itself (its packet buffer holds more) */
#define WORLD_DRAW_DIST 150.0f   /* metres */
#ifndef COD4PS2_TOUR_SECONDS
#define COD4PS2_TOUR_SECONDS 3.0f
#endif
#define TOUR_SECONDS COD4PS2_TOUR_SECONDS
#ifndef COD4PS2_TOUR_START
#define COD4PS2_TOUR_START 0   /* first spawn of the debug tour (build with -DCOD4PS2_TOUR_START=n to inspect a view) */
#endif
#define MAX_VIS 8192   /* batches in view: a split map can put several thousand there, and those past the limit are not drawn */
#define VRAM_TEX_LIMIT (4096u * 1024u - 256u * 1024u)   /* leave 256 KiB of VRAM free */
#define STQ_FLUSH 3000            /* vertices per gsKit list call; flushed before a polygon could overflow it */
#define STQ_CAP (STQ_FLUSH + 3 * MAX_POLY)

static const Clp *g_clp;
static float (*g_tv)[3];      /* camera XYZ only. Unpack UVs for surviving triangles. */
static uint8_t *g_tvf;         /* per vertex of that batch: the VU1 would reject it */
static uint64_t *g_mip_tbp;   /* per material: GS MIPTBP1 (levels 1..3) */
static uint8_t *g_mip_n;      /* per material: resident mip levels below the base */
static float *g_mip_dens;     /* per material: mean log2(texels per metre) over the mesh, for the LOD bias */
static GSTEXTURE *g_mtex;     /* one per RMS material; Vram == 0 means not resident */
static GSPRIMSTQPOINT *g_stq;
#define CUTOUT_DRAW_DIST 12.0f   /* scene units (metres): cut-outs start to fade here ... */
#define CUTOUT_FADE_END 17.0f    /* ... and are gone here */
/* Blended layers (terrain blends, decals) are drawn out to a depth that follows how many of them are in view, and fade out over
 * its last part. A layer left out is one whose alpha has already reached zero, so nothing appears or vanishes at once. */
#define LAYER_TRIS_TARGET 8000u    /* blended triangles (before back-face culling) aimed for per frame */
#define LAYER_BATCH_TARGET 350u    /* ... and blended batches: each costs the EE a few microseconds to queue */
#define LAYER_BATCH_MAX 600u       /* never more blended batches than this; the farthest go first */
#define LAYER_END_MIN 14.0f
#define LAYER_END_MAX 80.0f
#define LAYER_FADE_PART 0.35f      /* of the end depth */
static float g_layer_end = 30.0f;
/* Pressure 0..1 shrinks what props and blended layers may spend once the solid surfaces have given up what they can and the frame
 * is still slow (scene_frame_time). At 0 nothing changes; at 1 props get half their triangles and layers about half theirs and
 * end 35 m out instead of 80. It moves slowly so that what leaves fades (props and layers fade by themselves). */
#define PRESS_PROP_TRIS_DROP 3000u
#define PRESS_LAYER_TRIS_DROP 4500u
#define PRESS_LAYER_END_DROP 45.0f
static float g_pressure;
static int g_press_force = -1;   /* the timing overlay's test toggle: 0 or 1 holds the pressure there, -1 follows the frame time */
static float press_now(void) { return g_press_force >= 0 ? (float)g_press_force : g_pressure; }
static float g_fade_a = 1.0f, g_fade_b = 0.0f;   /* the fade of the batch the EE is clipping (see Vu1Mat) */

static inline float fade_at(float a, float b, float depth)
{
    const float f = a - b * depth;
    return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
}
static uint32_t g_cyc_xform, g_cyc_tri, g_cyc_add;
/* Visibility data of the world batches, built at load. The records are ordered along a space-filling curve and grouped into
 * clusters, so a cluster outside the view rejects its CULL_CLUSTER batches with one test. */
#define CULL_CLUSTER 16u
typedef struct {
    float x, y, z, r;      /* bounding sphere, scene space */
    float weight;          /* 1 / sqrt(triangles + 8): the cost-aware part of the draw-order key */
    uint16_t batch;
    uint8_t cls, sk;
} CullRec;
static CullRec *g_cull;
/* A limit on the solid surface groups queued a frame (nearest first). It follows the frame time (scene_frame_time), so that a
 * heavy view gives up its farthest surfaces rather than 30 frames a second. What crosses the limit fades over a few frames
 * instead of appearing or vanishing. */
#define SOLID_BATCH_MAX 1900u
#define SOLID_BATCH_MIN 900u       /* about what was drawn before the limit existed */
#define SOLID_FADING_MAX 200u      /* extra ones that may still be fading out */
#define FRAME_SLOW_MS 31.0f        /* of the 33.3 ms a frame has at 30 a second: above this the limit comes down ... */
#define FRAME_CALM_MS 27.0f        /* ... and below this it goes back up */
static unsigned g_solid_max = SOLID_BATCH_MAX;
/* The same limit counted in triangles (the batch's own count, an upper bound: cluster culling sends fewer). A batch holds dozens
 * of triangles, so a limit on batches alone stops at 900 batches however many triangles those are. This one follows the frame
 * time the same way but can go much lower, and drops the farthest solid surfaces first (the draw order is nearest first). It is
 * only a ceiling when the frame is slow: a calm frame lets it climb back to SOLID_TRIS_MAX, which no map reaches. */
#define SOLID_TRIS_MAX 200000u
#define SOLID_TRIS_MIN 10000u
#define SOLID_TRIS_UP 300u         /* per calm frame */
#define SOLID_SLOW_MS 29.0f        /* above this the triangle limit comes down: early enough to stay inside the 33.3 ms of a 30 Hz frame */
#define SOLID_CALM_MS 25.0f        /* below this it climbs back */
#define SOLID_TARGET_MS 27.0f      /* what a slow frame is brought down to */
#define SOLID_SCALE_K 2.0f         /* the solid triangles are only part of the frame, so they are cut by this times the excess share */
#define SOLID_CUT_MAX 0.5f         /* the largest cut of one update */
static unsigned g_solid_tris_max = SOLID_TRIS_MAX;
static int g_tri_cap_on = 1;   /* OPTIONS > PERFORMANCE switch; off keeps the limit at SOLID_TRIS_MAX */
/* The values above as the player sets them (OPTIONS > PERFORMANCE, scene_set_tuning); these are the defaults. */
static float g_slow_ms = SOLID_SLOW_MS, g_calm_ms = SOLID_CALM_MS, g_target_ms = SOLID_TARGET_MS, g_cut_max = SOLID_CUT_MAX;
static unsigned g_tris_min = SOLID_TRIS_MIN;
static unsigned g_last_solid_tris;   /* the solid triangles the last frame queued (batch counts, an upper bound) */
static uint8_t *g_wfade;           /* per batch: high nibble the frame it was last in view (1..15, 0 never), low its visibility 0..15 */
static unsigned g_wframe;
static float (*g_csph)[4];   /* per cluster: bounding sphere */
static unsigned g_ncull;
static uint32_t g_cyc_list;   /* EE cycles spent inside gsKit list submission during the current world_draw */
#define STQ_SUBMIT(gs_, tex_, n_) do { uint32_t t0_ = ee_cycles(); gsKit_prim_list_triangle_goraud_texture_stq_3d((gs_), (tex_), (n_), g_stq); g_cyc_list += ee_cycles() - t0_; } while (0)
static unsigned g_tex_resident, g_tex_total, g_tex_vram;
static int g_vu_ok;           /* VU1 world path initialised */
static uint32_t g_cyc_vu;     /* EE cycles spent submitting / waiting for VU1 chains during the current world_draw */
static int g_tour_on = 1;
static int g_fix_setup = 1, g_fix_overlap = 1, g_fix_clip = 1, g_fix_vu1 = 1, g_fix_sort = 1;
static int g_bilinear = 1;   /* sample the nearest mip level only, instead of blending the two around it */
static float g_tour_t;
static unsigned g_tour_i;

/* CoD4 (x east, y north, z up) -> scene (x right, y up, z forward when yaw = 0). */
static void world_to_scene(const float w[3], float s[3])
{
    s[0] = w[0] * WORLD_SCALE;
    s[1] = w[2] * WORLD_SCALE;
    s[2] = w[1] * WORLD_SCALE;
}

static void tour_goto(Camera *c, unsigned i)
{
    if (!g_clp || g_clp->n_spawns == 0)
        return;
    const ClpSpawn *sp = &g_clp->spawns[i % g_clp->n_spawns];
    float w[3] = { sp->origin[0], sp->origin[1], sp->origin[2] + EYE_UNITS }, s[3];
    world_to_scene(w, s);
    c->x = s[0]; c->y = s[1]; c->z = s[2];
    c->yaw = 1.5707963f - sp->angles[1] * 0.017453292f;   /* CoD4 yaw 0 = +x, counter-clockwise; scene yaw 0 = +y, clockwise */
    c->pitch = 0.0f;
#ifdef COD4PS2_CAM_X   /* debug: fixed camera in CoD4 world units; scene yaw in degrees (0 = +world y, clockwise) */
    {
        float cw[3] = { COD4PS2_CAM_X, COD4PS2_CAM_Y, COD4PS2_CAM_Z }, cs[3];
        world_to_scene(cw, cs);
        c->x = cs[0]; c->y = cs[1]; c->z = cs[2];
        c->yaw = COD4PS2_CAM_YAW * 0.017453292f;
        c->pitch = 0.0f;
    }
#endif
}

/* Uploads the PSMT8 textures (palette + indices straight from the pack) most-used first until VRAM is full. */
/* Texture density per material (mean log2 of texels per metre over every triangle edge): the GS derives LOD from 1/w alone, so the
 * per-material constant K must supply the texture scale (K = 16 * (density - log2 fx)). */
static void compute_mip_density(const Rms *r)
{
    float sum[256], cnt[256];
    const uint32_t nm = r->n_materials < 256u ? r->n_materials : 256u;
    for (uint32_t i = 0; i < nm; i++) { sum[i] = 0.0f; cnt[i] = 0.0f; g_mip_dens[i] = 0.0f; }
    for (uint32_t bi = 0; bi < r->n_batches; bi++) {
        const RmsBatch *b = &r->batches[bi];
        if (b->material >= nm) continue;
        const RmsMaterial *mt = &r->materials[b->material];
        if (!mt->tex_w) continue;
        const RmsVert *bv = r->verts + b->first_vert;
        const uint16_t *ix = r->indices + b->first_index;
        float ext[3];
        for (int k = 0; k < 3; k++) ext[k] = (b->maxs[k] - b->mins[k]) * (1.0f / 65535.0f) * WORLD_SCALE;
        for (unsigned t = 0; t + 2 < b->n_indices; t += 3 * 4) {   /* every 4th triangle is plenty */
            for (int e = 0; e < 3; e++) {
                const RmsVert *a = &bv[ix[t + e]], *c = &bv[ix[t + (e + 1) % 3]];
                float dp = 0.0f;
                for (int k = 0; k < 3; k++) { float d = ((float)a->p[k] - (float)c->p[k]) * ext[k]; dp += d * d; }
                float du = ((float)a->uv[0] - (float)c->uv[0]) * b->uv_scale[0] * (float)mt->tex_w;
                float dv = ((float)a->uv[1] - (float)c->uv[1]) * b->uv_scale[1] * (float)mt->tex_h;
                float dt = du * du + dv * dv;
                if (dp < 1e-8f || dt < 1e-8f) continue;
                sum[b->material] += 0.5f * log2f(dt / dp);   /* log2 of texels per metre */
                cnt[b->material] += 1.0f;
            }
        }
    }
    for (uint32_t i = 0; i < nm; i++) g_mip_dens[i] = cnt[i] > 0.0f ? sum[i] / cnt[i] : 0.0f;
}

/* VRAM for the stand-in of a material whose full texture does not fit: its smallest mip level and its palette. */
static u32 lowres_size(const RmsMaterial *mt)
{
    const unsigned k = rms_tex_mip_count(mt->tex_w, mt->tex_h);
    return gsKit_texture_size(mt->tex_w >> k, mt->tex_h >> k, GS_PSM_T8) + gsKit_texture_size(16, 16, GS_PSM_CT32);
}

static void upload_textures(GSGLOBAL *gs, const Rms *r)
{
    g_tex_resident = g_tex_total = g_tex_vram = 0;
    unsigned before = gfx_vram_used(gs), lowres = 0;
    u32 reserve = 0;   /* kept back so that every later material can at least get its stand-in */
    for (uint32_t m = 0; m < r->n_materials; m++)
        if (r->materials[m].tex_w) reserve += lowres_size(&r->materials[m]);
    for (uint32_t m = 0; m < r->n_materials; m++) {
        const RmsMaterial *mt = &r->materials[m];
        GSTEXTURE *t = &g_mtex[m];
        memset(t, 0, sizeof *t);
        g_mip_n[m] = 0; g_mip_tbp[m] = 0;
        if (!mt->tex_w)
            continue;
        g_tex_total++;
        u32 sz = gsKit_texture_size(mt->tex_w, mt->tex_h, GS_PSM_T8);
        u32 csz = gsKit_texture_size(16, 16, GS_PSM_CT32);
        unsigned nmip = (rms_tex_mip_count(mt->tex_w, mt->tex_h) > 3u ? 3u : rms_tex_mip_count(mt->tex_w, mt->tex_h));   /* MIPTBP1 holds levels 1..3 */
        for (unsigned k = 1; k <= nmip; k++) sz += gsKit_texture_size(mt->tex_w >> k, mt->tex_h >> k, GS_PSM_T8);
        reserve -= lowres_size(mt);
        unsigned base = 0;   /* the mip level uploaded as level 0 */
        if (gfx_vram_used(gs) + sz + csz + reserve > VRAM_TEX_LIMIT) {
            /* A surface with no texture would be drawn flat by the EE, which is slow: upload the smallest level instead. */
            base = rms_tex_mip_count(mt->tex_w, mt->tex_h);
            nmip = 0;
            sz = gsKit_texture_size(mt->tex_w >> base, mt->tex_h >> base, GS_PSM_T8);
            if (gfx_vram_used(gs) + sz + csz > VRAM_TEX_LIMIT)
                continue;
        }
        t->Width = mt->tex_w >> base;
        t->Height = mt->tex_h >> base;
        t->PSM = GS_PSM_T8;
        t->ClutPSM = GS_PSM_CT32;
        t->TBW = (t->Width + 63) / 64;
        t->Mem = (u32 *)(base ? rms_tex_mip(r, m, base) : rms_tex_pixels(r, m));
        t->Clut = (u32 *)rms_tex_palette(r, m);
        t->Filter = GS_FILTER_LINEAR;
        /* gsKit copies this field into TEX0.CSM (bit 55): 0 = CSM1. The GS_CLUT_STOREMODE_* names do not apply (1 selects CSM2 and
         * scrambles every palette). CLD is always set by gsKit. */
        t->ClutStorageMode = 0;
        t->Vram = gsKit_vram_alloc(gs, sz, GSKIT_ALLOC_USERBUFFER);
        t->VramClut = gsKit_vram_alloc(gs, csz, GSKIT_ALLOC_USERBUFFER);
        if (t->Vram == GSKIT_ALLOC_ERROR || t->VramClut == GSKIT_ALLOC_ERROR) {
            t->Vram = 0;
            continue;
        }
        gsKit_texture_upload(gs, t);
        /* Mip levels share the base palette. Each level is a texture of its own in VRAM; MIPTBP1 packs their base and width. */
        g_mip_n[m] = 0; g_mip_tbp[m] = 0;
        for (unsigned k = 1; k <= nmip; k++) {
            GSTEXTURE lv = *t;
            lv.Width = mt->tex_w >> k; lv.Height = mt->tex_h >> k;
            lv.TBW = (lv.Width + 63) / 64;
            lv.Mem = (u32 *)rms_tex_mip(r, m, k);
            lv.Vram = gsKit_vram_alloc(gs, gsKit_texture_size(lv.Width, lv.Height, GS_PSM_T8), GSKIT_ALLOC_USERBUFFER);
            if (lv.Vram == GSKIT_ALLOC_ERROR) break;
            gsKit_texture_upload(gs, &lv);
            g_mip_tbp[m] |= ((uint64_t)(lv.Vram / 256) | ((uint64_t)lv.TBW << 14)) << (20u * (k - 1u));
            g_mip_n[m] = (uint8_t)k;
        }
        if (base) lowres++; else g_tex_resident++;
    }
    g_tex_vram = gfx_vram_used(gs) - before;
    g_vram_tex += g_tex_vram;
    printf("scene: %u of %u world textures resident in VRAM, %u more at low resolution (%u KiB), %u KiB VRAM in use\n", g_tex_resident,
           g_tex_total, lowres, g_tex_vram / 1024, gfx_vram_used(gs) / 1024);
}

static uint32_t g_world_vram_base, g_world_perm_mark;   /* VRAM pointer and perm-arena mark from before the first world load, so a map change can start over */
static int g_world_base_set;
static unsigned g_world_tex_stat_base;

/* Forget the current world: the next scene_set_world starts from the same VRAM pointer and perm-arena mark as the first one did. */
void scene_unload_world(GSGLOBAL *gs, Arena *perm)
{
    g_rms = NULL;
    g_vu_ok = 0;
    if (g_world_base_set) {
        gs->CurrentPointer = g_world_vram_base;
        g_vram_tex = g_world_tex_stat_base;
        arena_reset_to(perm, g_world_perm_mark);
    }
}

static int props_init(Arena *perm, const Rms *r);
static int cull_init(Arena *perm, const Rms *r);

int scene_set_world(GSGLOBAL *gs, const Rms *rms, const Clp *clp, Arena *perm)
{
    if (!g_world_base_set) { g_world_base_set = 1; g_world_vram_base = gs->CurrentPointer; g_world_tex_stat_base = g_vram_tex; g_world_perm_mark = (uint32_t)arena_mark(perm); }
    unsigned mx = 0;
    for (uint32_t i = 0; i < rms->n_batches; i++)
        if (rms->batches[i].n_verts > mx)
            mx = rms->batches[i].n_verts;
    g_tv = arena_alloc(perm, (size_t)mx * sizeof(*g_tv), 16);
    g_tvf = (uint8_t *)arena_alloc(perm, mx ? mx : 1, 16);
    g_stq = (GSPRIMSTQPOINT *)arena_alloc(perm, sizeof(GSPRIMSTQPOINT) * STQ_CAP, 16);
    const int cull_ok = cull_init(perm, rms);
    if (clp)   /* the first spawns as lines for cod4ps2/view.txt (x y z yaw pitch, eye height), for repeatable A/B captures */
        for (unsigned i = 0; i < clp->n_spawns && i < 8u; i++)
            printf("pose %u: %.1f %.1f %.1f %.1f 0\n", i, (double)clp->spawns[i].origin[0], (double)clp->spawns[i].origin[1],
                   (double)(clp->spawns[i].origin[2] + EYE_UNITS), (double)clp->spawns[i].angles[1]);
    g_mtex = (GSTEXTURE *)arena_alloc(perm, sizeof(GSTEXTURE) * (rms->n_materials ? rms->n_materials : 1), 16);
    g_mip_tbp = (uint64_t *)arena_alloc(perm, sizeof(uint64_t) * (rms->n_materials ? rms->n_materials : 1), 16);
    g_mip_n = (uint8_t *)arena_alloc(perm, (rms->n_materials ? rms->n_materials : 1), 16);
    g_mip_dens = (float *)arena_alloc(perm, sizeof(float) * (rms->n_materials ? rms->n_materials : 1), 16);
    if (!g_tv || !g_tvf || !g_stq || !cull_ok || !g_mtex || !g_mip_tbp || !g_mip_n || !g_mip_dens) {
        printf("scene: no room for the level in the permanent arena (%u of %u KiB used)\n", (unsigned)(perm->used / 1024u), (unsigned)(perm->size / 1024u));
        return 0;
    }
    if (!props_init(perm, rms))
        printf("scene: no room for the prop table\n");
    g_clp = clp;
    g_tour_on = 1;
    g_tour_t = 0.0f;
    g_tour_i = COD4PS2_TOUR_START;
    compute_mip_density(rms);
    upload_textures(gs, rms);
    {   /* the palettes and pixels live in VRAM now: when they are the tail of the map arena (packs written with rms/texdata last), give that memory back to the VU1 streams */
        Arena *ma = mem_arena(ARENA_MAP);
        const uint8_t *td = rms->texdata;
        dmaKit_wait(DMA_CHANNEL_GIF, 0);
        if (td >= ma->base && td < ma->base + ma->used) {
            size_t off = (size_t)(td - ma->base);
            if (off + rms->texdata_size <= ma->used && ma->used - (off + rms->texdata_size) <= 64u) {
                ma->used = off;
                printf("scene: released %u KiB of texture data after the VRAM upload\n", (unsigned)(rms->texdata_size / 1024u));
            }
        }
    }
    g_vu_ok = vu1w_init(gs, mem_arena(ARENA_MAP), rms);   /* ~3 MiB of unrolled streams: too big for the 2 MiB perm arena */
    printf("scene: VU1 world path %s\n", g_vu_ok ? "ready" : "unavailable (EE path only)");
    printf("scene: arenas after the world: map %u of %u KiB, perm %u of %u KiB\n", (unsigned)(mem_arena(ARENA_MAP)->used / 1024u),
           (unsigned)(mem_arena(ARENA_MAP)->size / 1024u), (unsigned)(perm->used / 1024u), (unsigned)(perm->size / 1024u));
    g_rms = rms;
    printf("scene: world mesh %u batches, %u verts, %u tris; scratch %u KiB\n", (unsigned)rms->n_batches, (unsigned)rms->n_verts,
           (unsigned)(rms->n_indices / 3), (unsigned)(mx * sizeof(*g_tv) / 1024));
    return 1;
}

/* ------------------------------------------------------------------ walk mode (world collision)
 * Standing player movement from sim/pm_stand.c (a subset of cod4-decomp sim::pm on the exact world trace in
 * collision/clp_trace.c): friction, acceleration, gravity, jump, slide + 18-unit step-up. Toggle with SQUARE; CROSS jumps, CIRCLE crouches, TRIANGLE toggles prone, L3 sprints. */
#include "sim/pm_stand.h"

static int g_walk;
static PmState g_pm;
static float g_pm_ms;      /* command clock, ms */

static void walk_enter(Camera *c)
{
    if (!g_clp || g_clp->n_nodes == 0)
        return;
    float o[3] = { c->x / WORLD_SCALE, c->z / WORLD_SCALE, c->y / WORLD_SCALE - EYE_UNITS };
    ClpTrace t;
    static const float hmin[3] = { -15.0f, -15.0f, 0.0f }, hmax[3] = { 15.0f, 15.0f, 70.0f };
    clp_box_trace(g_clp, &t, o, o, hmin, hmax, CLP_MASK_PLAYERSOLID);
    if (t.start_solid && g_clp->n_spawns) {   /* free-fly position is inside geometry: use a spawn */
        const ClpSpawn *sp = &g_clp->spawns[g_tour_i % g_clp->n_spawns];
        o[0] = sp->origin[0]; o[1] = sp->origin[1]; o[2] = sp->origin[2] + 1.0f;
    }
    g_pm_ms = 1000.0f;
    pm_stand_init(&g_pm, o, (int32_t)g_pm_ms);
    g_walk = 1;
}

static void walk_tick(Camera *c, const PadState *pad, float dt)
{
    c->yaw += pad->rx * 2.4f * dt * 1.5f;
    c->pitch -= pad->ry * 1.8f * dt * 1.5f;
    if (c->pitch > 1.45f) c->pitch = 1.45f;
    if (c->pitch < -1.45f) c->pitch = -1.45f;
    g_pm_ms += dt * 1000.0f;
    PmCmd cmd;
    cmd.forward = (int8_t)(pad->ly * 127.0f);
    cmd.right = (int8_t)(pad->lx * 127.0f);
    cmd.jump = (pad->down & PB_CROSS) != 0;
    cmd.crouch = (pad->down & PB_CIRCLE) != 0;   /* hold to crouch */
    {   /* TRIANGLE toggles prone; crouching or jumping stands up out of it */
        static int want_prone;
        if (pad->pressed & PB_TRIANGLE) want_prone = !want_prone;
        if (cmd.crouch || cmd.jump) want_prone = 0;
        cmd.prone = (uint8_t)want_prone;
    }
    cmd.sprint = (pad->down & PB_L3) != 0;       /* hold the left stick in to sprint (4 s budget, forward only) */
    cmd.yaw_deg = 90.0f - c->yaw * 57.29577951f;   /* scene yaw 0 = +world y, clockwise; CoD4 yaw 0 = +x, counter-clockwise */
    cmd.server_time = (int32_t)g_pm_ms;
    pm_stand_run(g_clp, &g_pm, &cmd);
    float w[3] = { g_pm.origin[0], g_pm.origin[1], g_pm.origin[2] + pm_stand_eye(&g_pm) }, s[3];
    world_to_scene(w, s);
    c->x = s[0]; c->y = s[1]; c->z = s[2];
}

static void world_tick(Camera *c, const PadState *pad, float dt)
{
#ifdef COD4PS2_WALK_TEST   /* debug: scripted walk (forward, slow turn, jump every 2 s) from spawn 0, position printed once a second */
    {
        static unsigned n;
        static PadState fake;
        if (n == 0) { g_tour_on = 0; tour_goto(c, 0); walk_enter(c); }
        fake = *pad;
        fake.ly = 1.0f; fake.rx = (n / 240) % 2 ? 0.3f : -0.1f; fake.down = ((n % 120) < 3) ? PB_CROSS : 0; if ((n / 180) % 2) fake.down |= PB_CIRCLE;
        walk_tick(c, &fake, dt);
        if (++n % 60 == 0) printf("walk: pos %.1f %.1f %.1f vel %.0f %.0f %.0f ground %d\n", g_pm.origin[0], g_pm.origin[1], g_pm.origin[2], g_pm.velocity[0], g_pm.velocity[1], g_pm.velocity[2], g_pm.grounded);
        return;
    }
#endif
    int touched = fabsf(pad->lx) > 0.3f || fabsf(pad->ly) > 0.3f || fabsf(pad->rx) > 0.3f || fabsf(pad->ry) > 0.3f ||
                  (pad->pressed & ~(PB_SELECT | PB_START)) != 0;
    if (pad->pressed & PB_START)
        g_tour_on = !g_tour_on;
    else if (touched)
        g_tour_on = 0;

    if (g_tour_on) {
        if (g_tour_t <= 0.0f) {
            tour_goto(c, g_tour_i);
            g_tour_i++;
            g_tour_t = TOUR_SECONDS;
        }
        g_tour_t -= dt;
#ifndef COD4PS2_CAM_X
        c->yaw += 0.15f * dt;   /* slow look-around so one spawn shows more than one direction */
#endif
        return;
    }

    if (g_clp && (pad->pressed & PB_SQUARE)) {
        if (g_walk) g_walk = 0; else walk_enter(c);
    }
    if (g_walk) {
        walk_tick(c, pad, dt);
        return;
    }
    c->yaw += pad->rx * 2.4f * dt * 1.5f;
    c->pitch -= pad->ry * 1.8f * dt * 1.5f;
    if (c->pitch > 1.45f) c->pitch = 1.45f;
    if (c->pitch < -1.45f) c->pitch = -1.45f;
    float sy = sinf(c->yaw), cy = cosf(c->yaw), sp = sinf(c->pitch), cp = cosf(c->pitch);
    float speed = 8.0f * ((pad->down & PB_L3) ? 3.0f : 1.0f);   /* m/s, free-fly */
    float fwd = pad->ly, strafe = pad->lx;
    c->x += (sy * cp * fwd + cy * strafe) * speed * dt;
    c->y += (sp * fwd) * speed * dt;
    c->z += (cy * cp * fwd - sy * strafe) * speed * dt;
    if (pad->down & PB_R1) c->y += speed * 0.5f * dt;
    if (pad->down & PB_L1) c->y -= speed * 0.5f * dt;
}

/* Solid surfaces: within each run of the nearest-first list, those of one material are put together, so that the GS keeps its
 * texture and state from one to the next. The depth test makes the picture independent of the order. */
#define GROUP_RUN 96u
static void group_materials(Vis *v, unsigned n, const Rms *r)
{
    for (unsigned at = 0; at < n; at += GROUP_RUN) {
        const unsigned end = at + GROUP_RUN < n ? at + GROUP_RUN : n;
        uint16_t mat[GROUP_RUN];
        mat[0] = r->batches[v[at].batch].material;
        for (unsigned i = at + 1; i < end; i++) {
            const Vis x = v[i];
            const uint16_t m = r->batches[x.batch].material;
            unsigned j = i;
            while (j > at && mat[j - 1u - at] > m) { v[j] = v[j - 1u]; mat[j - at] = mat[j - 1u - at]; j--; }
            v[j] = x;
            mat[j - at] = m;
        }
    }
}

/* The same grouping in one pass: each batch is chained to the previous one of its material in the run, and the chains are
 * written out in the order the materials first appear (which also stays nearer to nearest-first). A material that shares a
 * table entry with another one is only grouped less well. */
static void group_materials_chained(Vis *v, unsigned n, const Rms *r)
{
    static uint8_t last[256];   /* per material (low bits): its latest position in the run; checked before it is believed */
    for (unsigned at = 0; at < n; at += GROUP_RUN) {
        const unsigned len = n - at < GROUP_RUN ? n - at : GROUP_RUN;
        Vis run[GROUP_RUN];
        uint16_t mat[GROUP_RUN];
        uint8_t next[GROUP_RUN], head[GROUP_RUN];
        unsigned heads = 0;
        for (unsigned i = 0; i < len; i++) {
            run[i] = v[at + i];
            const uint16_t m = r->batches[run[i].batch].material;
            const unsigned j = last[m & 255u];
            mat[i] = m;
            next[i] = 0;   /* 0 ends a chain: position 0 can only start one */
            if (j < i && mat[j] == m) next[j] = (uint8_t)i;
            else head[heads++] = (uint8_t)i;
            last[m & 255u] = (uint8_t)i;
        }
        unsigned o = at;
        for (unsigned h = 0; h < heads; h++) {
            unsigned i = head[h];
            do { v[o++] = run[i]; i = next[i]; } while (i);
        }
    }
}

static inline unsigned outcode(const CV *p, const View *v)
{
    unsigned o = 0;
    if (p->z < NEAR_Z) o |= 1;
    if (p->x > v->gx * p->z) o |= 2;
    if (-p->x > v->gx * p->z) o |= 4;
    if (p->y > v->gy * p->z) o |= 8;
    if (-p->y > v->gy * p->z) o |= 16;
    return o;
}

static inline int clamp255(float x) { return x < 0.0f ? 0 : (x > 255.0f ? 255 : (int)x); }

/* The camera transform of two quantised vertices on VU0 (macro mode, the EE's own vector unit: nothing else in the program uses it). The
 * R5900 FPU is not pipelined; this does the three multiplies and three adds for all of x, y, z at once. The sums keep the order of the
 * scalar expression, ((t + px*cx) + py*cy) + pz*cz; the VU rounds toward zero, so results can differ from the FPU's in the last bit (the
 * guard margins on the reject test cover that). `cols`: the three matrix columns and then t, 16 floats, 16-byte aligned; `out`: two
 * results, 8 floats, 16-byte aligned. */
#define CLIP_VU0 1
static int g_clip_vu0;   /* off unless SELECT+RIGHT turns it on (timing overlay up): the VU0 path is not bit for bit the FPU's and is untimed on a console */
#if CLIP_VU0
static inline void xform2_vu0(const uint16_t *p0, const uint16_t *p1, const float *cols, float *out)
{
    unsigned long a0, b0, c0, a1, b1, c1;
    __asm__ volatile(
        "lqc2 $vf4, 0(%[cols])\n"
        "lqc2 $vf5, 16(%[cols])\n"
        "lqc2 $vf6, 32(%[cols])\n"
        "lqc2 $vf7, 48(%[cols])\n"
        "lhu %[a0], 0(%[p0])\n"
        "lhu %[b0], 2(%[p0])\n"
        "lhu %[c0], 4(%[p0])\n"
        "lhu %[a1], 0(%[p1])\n"
        "lhu %[b1], 2(%[p1])\n"
        "lhu %[c1], 4(%[p1])\n"
        "dsll %[b0], %[b0], 16\n"
        "dsll32 %[c0], %[c0], 0\n"
        "dsll %[b1], %[b1], 16\n"
        "dsll32 %[c1], %[c1], 0\n"
        "or %[a0], %[a0], %[b0]\n"
        "or %[a1], %[a1], %[b1]\n"
        "or %[a0], %[a0], %[c0]\n"
        "or %[a1], %[a1], %[c1]\n"
        "pextlh %[a0], $0, %[a0]\n"
        "pextlh %[a1], $0, %[a1]\n"
        "qmtc2 %[a0], $vf8\n"
        "qmtc2 %[a1], $vf9\n"
        "vitof0.xyzw $vf8, $vf8\n"
        "vitof0.xyzw $vf9, $vf9\n"
        "vmulx.xyzw $vf10, $vf4, $vf8\n"
        "vmulx.xyzw $vf13, $vf4, $vf9\n"
        "vmuly.xyzw $vf11, $vf5, $vf8\n"
        "vmuly.xyzw $vf14, $vf5, $vf9\n"
        "vmulz.xyzw $vf12, $vf6, $vf8\n"
        "vmulz.xyzw $vf15, $vf6, $vf9\n"
        "vadd.xyzw $vf10, $vf7, $vf10\n"
        "vadd.xyzw $vf13, $vf7, $vf13\n"
        "vadd.xyzw $vf10, $vf10, $vf11\n"
        "vadd.xyzw $vf13, $vf13, $vf14\n"
        "vadd.xyzw $vf10, $vf10, $vf12\n"
        "vadd.xyzw $vf13, $vf13, $vf15\n"
        "sqc2 $vf10, 0(%[out])\n"
        "sqc2 $vf13, 16(%[out])\n"
        : [a0] "=&r"(a0), [b0] "=&r"(b0), [c0] "=&r"(c0), [a1] "=&r"(a1), [b1] "=&r"(b1), [c1] "=&r"(c1)
        : [p0] "r"(p0), [p1] "r"(p1), [cols] "r"(cols), [out] "r"(out)
        : "memory");
}
#endif

/* tl, ntl: only these triangles of the batch need looking at (the VU1 drew the rest); NULL: all of them. */
static void draw_batch(GSGLOBAL *gs, const View *vp, const Rms *r, const RmsBatch *b, SceneStats *st, unsigned *budget, int zbias, int violators_only, const uint16_t *tl, unsigned ntl)
{
    const View v = *vp;
    const unsigned ntri = b->n_indices / 3;
    const RmsMaterial *m = &r->materials[b->material];
    GSTEXTURE *tex = g_mtex[b->material].Vram ? &g_mtex[b->material] : NULL;
    const RmsVert *bv = r->verts + b->first_vert;
    const uint16_t *ix = r->indices + b->first_index;

    const uint32_t c_a = ee_cycles();
    /* Dequantise, world_to_scene and the view rotation folded into one affine transform of the quantised position. */
    float mx[3][3], tx[3], ext[3];
    {
        float o[3];
        world_to_scene(b->mins, o);
        o[0] -= v.pos.x; o[1] -= v.pos.y; o[2] -= v.pos.z;
        const V3 *row[3] = { &v.right, &v.up, &v.fwd };
        for (int k = 0; k < 3; k++) ext[k] = (b->maxs[k] - b->mins[k]) * (1.0f / 65535.0f);
        /* world_to_scene scales axes and swaps Y/Z. Each basis vector has
         * only one nonzero component. Keep the scale before the rotation. */
        for (int j = 0; j < 3; j++) {
            tx[j] = o[0] * row[j]->x + o[1] * row[j]->y + o[2] * row[j]->z;
            mx[j][0] = ext[0] * WORLD_SCALE * row[j]->x;
            mx[j][1] = ext[1] * WORLD_SCALE * row[j]->z;
            mx[j][2] = ext[2] * WORLD_SCALE * row[j]->y;
        }
    }
#if CLIP_VU0
    static float cols[16] __attribute__((aligned(16)));
    static float res[8] __attribute__((aligned(16)));
    if (g_clip_vu0 && !tl && b->n_verts >= 2) {
        for (int c = 0; c < 3; c++) { cols[4 * c] = mx[0][c]; cols[4 * c + 1] = mx[1][c]; cols[4 * c + 2] = mx[2][c]; cols[4 * c + 3] = 0.0f; }
        cols[12] = tx[0]; cols[13] = tx[1]; cols[14] = tx[2]; cols[15] = 0.0f;
    }
#endif
    /* With violators_only, mark each vertex the VU1 would reject, once: most triangles have none and are skipped at once. */
    const float lim_x = 1400.0f * 1.005f * 0.995f / v.fx, lim_y = 1400.0f * 1.005f * 0.995f / v.fy;
    if (!tl && violators_only && (!g_clip_vu0 || (uint32_t)(b - r->batches) < r->n_world_batches))
        tl = vu1w_clip_tris(r, (uint32_t)(b - r->batches), mx, tx, lim_x, lim_y, v.gx, v.gy, NEAR_Z, &ntl);
    unsigned violating = 0, n_viol = 0;
    /* Two vertices at a time: the R5900 FPU takes several cycles per operation, and the second vertex's multiplies fill the first one's
     * waits. The sums are written in the same order as for one vertex, so the numbers are bit for bit the same. */
    const unsigned nv = tl ? 0u : b->n_verts;
    unsigned i = 0;
    for (; i + 1u < nv; i += 2u) {
        float *o = g_tv[i], *o1 = g_tv[i + 1u];
        float x0, y0, z0, x1, y1, z1;
#if CLIP_VU0
        if (g_clip_vu0) {
            xform2_vu0(bv[i].p, bv[i + 1u].p, cols, res);
            x0 = res[0]; y0 = res[1]; z0 = res[2]; x1 = res[4]; y1 = res[5]; z1 = res[6];
        } else
#endif
        {
            const float p0x = bv[i].p[0], p0y = bv[i].p[1], p0z = bv[i].p[2];
            const float p1x = bv[i + 1u].p[0], p1y = bv[i + 1u].p[1], p1z = bv[i + 1u].p[2];
            x0 = tx[0] + p0x * mx[0][0] + p0y * mx[0][1] + p0z * mx[0][2];
            x1 = tx[0] + p1x * mx[0][0] + p1y * mx[0][1] + p1z * mx[0][2];
            y0 = tx[1] + p0x * mx[1][0] + p0y * mx[1][1] + p0z * mx[1][2];
            y1 = tx[1] + p1x * mx[1][0] + p1y * mx[1][1] + p1z * mx[1][2];
            z0 = tx[2] + p0x * mx[2][0] + p0y * mx[2][1] + p0z * mx[2][2];
            z1 = tx[2] + p1x * mx[2][0] + p1y * mx[2][1] + p1z * mx[2][2];
        }
        o[0] = x0; o[1] = y0; o[2] = z0;
        o1[0] = x1; o1[1] = y1; o1[2] = z1;
        if (violators_only) {
            const unsigned out0 = z0 < NEAR_Z * 1.005f || fabsf(x0) > lim_x * z0 || fabsf(y0) > lim_y * z0;
            const unsigned out1 = z1 < NEAR_Z * 1.005f || fabsf(x1) > lim_x * z1 || fabsf(y1) > lim_y * z1;
            const CV q0 = { x0, y0, z0, 0.0f, 0.0f }, q1 = { x1, y1, z1, 0.0f, 0.0f };
            g_tvf[i] = (uint8_t)(out0 | (outcode(&q0, &v) << 1));   /* bit 0: the VU1 rejects it; above: view planes it is outside */
            g_tvf[i + 1u] = (uint8_t)(out1 | (outcode(&q1, &v) << 1));
            violating |= out0 | out1;
            n_viol += out0 + out1;
        }
    }
    for (; i < nv; i++) {
        const float px = bv[i].p[0], py = bv[i].p[1], pz = bv[i].p[2];
        float *o = g_tv[i];
        o[0] = tx[0] + px * mx[0][0] + py * mx[0][1] + pz * mx[0][2];
        o[1] = tx[1] + px * mx[1][0] + py * mx[1][1] + pz * mx[1][2];
        o[2] = tx[2] + px * mx[2][0] + py * mx[2][1] + pz * mx[2][2];
        if (violators_only) {
            const unsigned out = o[2] < NEAR_Z * 1.005f || fabsf(o[0]) > lim_x * o[2] || fabsf(o[1]) > lim_y * o[2];
            const CV p = { o[0], o[1], o[2], 0.0f, 0.0f };
            g_tvf[i] = (uint8_t)(out | (outcode(&p, &v) << 1));
            violating |= out;
            n_viol += out;
        }
    }
    unsigned nxf = 0;
    if (tl) {   /* only the corners of the listed triangles, each once (0xFF in the flags: not done yet; a done one is at most 0x3F) */
        /* Dense lists used to walk the indices twice just to invalidate the flags.
         * Keep scattered invalidation for a few triangles in a very large batch. */
        if (b->n_verts <= 8u * ntl) {
            memset(g_tvf, 0xFF, b->n_verts);
        } else {
            for (unsigned q = 0; q < ntl; q++) {
                const uint16_t *tri = ix + 3u * tl[q];
                g_tvf[tri[0]] = g_tvf[tri[1]] = g_tvf[tri[2]] = 0xFFu;
            }
        }
        for (unsigned q = 0; q < ntl; q++) {
            const uint16_t *tri = ix + 3u * tl[q];
            for (int k = 0; k < 3; k++) {
                const unsigned vi = tri[k];
                if (g_tvf[vi] != 0xFFu) continue;
                nxf++;
                const float px = bv[vi].p[0], py = bv[vi].p[1], pz = bv[vi].p[2];
                float *o = g_tv[vi];
                o[0] = tx[0] + px * mx[0][0] + py * mx[0][1] + pz * mx[0][2];
                o[1] = tx[1] + px * mx[1][0] + py * mx[1][1] + pz * mx[1][2];
                o[2] = tx[2] + px * mx[2][0] + py * mx[2][1] + pz * mx[2][2];
                const unsigned out = o[2] < NEAR_Z * 1.005f || fabsf(o[0]) > lim_x * o[2] || fabsf(o[1]) > lim_y * o[2];
                const CV p = { o[0], o[1], o[2], 0.0f, 0.0f };
                g_tvf[vi] = (uint8_t)(out | (outcode(&p, &v) << 1));
                violating |= out;
                n_viol += out;
            }
        }
        perf_add(PERF_XV, nxf); perf_add(PERF_XVIOL, n_viol);
        if ((uint32_t)(b - r->batches) < r->n_world_batches) perf_add(PERF_XV_LIST, nxf);
    }
    if (violators_only && !tl) {
        perf_add(PERF_XV, nv); perf_add(PERF_XVIOL, n_viol);
        if ((uint32_t)(b - r->batches) < r->n_world_batches) perf_add(PERF_XV_FULL, nv);
    }
    st->w_batches_drawn++;
    const uint32_t c_b = ee_cycles();
    g_cyc_xform += c_b - c_a;

    /* The VU1 path's colours were worked out at load, with the same light: the EE need not do it again for what it clips. */
    const uint8_t *baked = g_fix_clip && violators_only ? vu1w_colors((uint32_t)(b - r->batches)) : NULL;
    unsigned nstq = 0;
    const unsigned nloop = tl ? ntl : ntri;
    for (unsigned t = 0; t < (violators_only && !violating ? 0u : nloop); t++) {
        if (*budget == 0) {
            st->w_tris_over_budget += nloop - t;
            break;
        }
        const unsigned tt = tl ? tl[t] : t;
        unsigned id[3] = { ix[3 * tt], ix[3 * tt + 1], ix[3 * tt + 2] };
        /* The batch was drawn by the VU1, which drops every triangle with a vertex nearer than the near limit or outside the guard
         * band (vu1_world.vsm); only those are drawn here, clipped. The margin makes this set a superset (a sliver may be drawn
         * twice, never missed). */
        unsigned outside = 0;
        if (violators_only) {
            const unsigned f0 = g_tvf[id[0]], f1 = g_tvf[id[1]], f2 = g_tvf[id[2]];
            const unsigned combined = f0 | f1 | f2;
            if (!(combined & 1u) || ((f0 & f1 & f2) >> 1))
                continue;
            outside = combined >> 1;   /* same view and XYZ as the transform pass */
        }
        CV p[MAX_POLY], tmp[MAX_POLY];
        for (int k = 0; k < 3; k++) {
            const float *o = g_tv[id[k]];
            p[k] = (CV){ o[0], o[1], o[2], bv[id[k]].uv[0] * b->uv_scale[0], bv[id[k]].uv[1] * b->uv_scale[1] };
        }
        if (violators_only) {
            perf_add(PERF_XTRI, 1u);
            bench_clip_candidate((uint32_t)(b - r->batches), tt, outside);
        } else {
            const unsigned o0 = outcode(&p[0], &v), o1 = outcode(&p[1], &v), o2 = outcode(&p[2], &v);
            if (o0 & o1 & o2) continue;
            outside = o0 | o1 | o2;
        }

        /* Debug shading: headlight on the camera-space face normal (the mesh has no normals yet). */
        float ax = p[1].x - p[0].x, ay = p[1].y - p[0].y, az = p[1].z - p[0].z;
        float bx = p[2].x - p[0].x, by = p[2].y - p[0].y, bz = p[2].z - p[0].z;
        float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
        float len2 = nx * nx + ny * ny + nz * nz;
        if (len2 < 1e-12f)
            continue;
        /* Back-face cull. The converter winds every triangle so its geometric normal agrees with the vertex normals (CoD4 world,
         * right-handed). Measured in PCSX2 (culling on showed only the far inner sides): a front face has n . p0 < 0 here. */
        if (nx * p[0].x + ny * p[0].y + nz * p[0].z >= 0.0f) {
            st->w_tris_backface++;
            continue;
        }
        int shade256 = 0;
        if ((!baked || !tex) && GFX_CLASSIC && g_fix_clip) {
            static const float up[3] = { 0.0f, 0.0f, 1.0f };
            shade256 = (int)(vu1w_static_shade(up) * 460.8f);   /* the flat light does not depend on the face */
        } else if (!baked || !tex) {   /* the same view-independent light as the VU1 path (world normal from the quantised positions), so the two paths match */
            const RmsVert *q0 = &bv[id[0]], *q1 = &bv[id[1]], *q2 = &bv[id[2]];
            float a3[3], c3w[3], wn[3];
            for (int k = 0; k < 3; k++) { a3[k] = (q1->p[k] - q0->p[k]) * ext[k]; c3w[k] = (q2->p[k] - q0->p[k]) * ext[k]; }
            wn[0] = a3[1] * c3w[2] - a3[2] * c3w[1]; wn[1] = a3[2] * c3w[0] - a3[0] * c3w[2]; wn[2] = a3[0] * c3w[1] - a3[1] * c3w[0];
            float wl = sqrtf(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
            if (wl > 1e-12f) { wn[0] /= wl; wn[1] /= wl; wn[2] /= wl; } else { wn[0] = wn[1] = 0.0f; wn[2] = 1.0f; }
            shade256 = (int)(vu1w_static_shade(wn) * 460.8f);   /* 0.9 * 512: tint * shade >> 9 matches the VU1's sh = shade * 0.5 * 1.8 */
        }

        CV *a = p;
        int n = 3;
        if (outside) {
            const unsigned planes = g_fix_clip ? outside : 31u;   /* a plane no corner is outside cuts nothing */
            a = clip_polygon(p, tmp, &n, planes, v.gx, v.gy);
            if (n < 3)
                continue;
        }
        float sx[MAX_POLY], sy[MAX_POLY], q[MAX_POLY];
        int iz[MAX_POLY];
        for (int k = 0; k < n; k++) {
            q[k] = 1.0f / a[k].z;
            sx[k] = v.cx + a[k].x * q[k] * v.fx;
            sy[k] = v.cy - a[k].y * q[k] * v.fy;
            iz[k] = depth_to_z_inv(q[k]) + zbias;
            if (iz[k] > 65535) iz[k] = 65535;
        }

        if (tex) {
            /* Textured: perspective-correct ST/Q. Vertex tint (0..255) x shade -> modulate range 0..0x80 (0x80 = 1.0).
             * Clipped polygons take the first source vertex's tint (clipping interpolates position and UV only). */
            const uint8_t *vc = bv[id[0]].c;
            const int ca = (m->flags & (RMS_MF_DECAL | RMS_MF_BLEND)) && !(m->flags & RMS_MF_ADD) ? (vc[3] + 1) >> 1 : 0x80;   /* decal vertex alpha weights the blend */
            /* Unclipped triangles keep per-vertex tint (gouraud), as the VU1 path does, so a batch switching between the two paths
             * does not change look; clipped polygons fall back to the first vertex's tint. */
            const int gouraud = !outside;
            uint8_t tr_[3], tg_[3], tb_[3];
            for (int k = 0; k < 3; k++) {
                if (baked) {
                    const uint8_t *c3 = baked + 12u * tt + 4u * (gouraud ? (unsigned)k : 0u);
                    tr_[k] = c3[0]; tg_[k] = c3[1]; tb_[k] = c3[2];
                    continue;
                }
                const uint8_t *c3 = gouraud ? bv[id[k]].c : vc;
                int cr = (c3[0] * shade256) >> 9, cg = (c3[1] * shade256) >> 9, cb = (c3[2] * shade256) >> 9;   /* tint x shade x 0.5, 0..0x80 */
                tr_[k] = (uint8_t)(cr > 255 ? 255 : cr); tg_[k] = (uint8_t)(cg > 255 ? 255 : cg); tb_[k] = (uint8_t)(cb > 255 ? 255 : cb);
            }
            if (nstq + 3 * (unsigned)(n - 2) > STQ_CAP) {
                STQ_SUBMIT(gs, tex, (int)nstq);
                nstq = 0;
            }
            for (int k = 1; k + 1 < n; k++) {
                const int tri[3] = { 0, k, k + 1 };
                for (int j = 0; j < 3; j++) {
                    int i = tri[j];
                    const int ci = gouraud ? i : 0;
                    g_stq[nstq].rgbaq = color_to_RGBAQ(tr_[ci], tg_[ci], tb_[ci], (uint8_t)((float)ca * fade_at(g_fade_a, g_fade_b, a[i].z)), q[i]);
                    g_stq[nstq].stq = vertex_to_STQ(a[i].u * q[i], a[i].v * q[i]);
                    g_stq[nstq].xyz2 = vertex_to_XYZ2(gs, sx[i], sy[i], iz[i]);
                    nstq++;
                }
                st->draw_tris++;
            }
            if (nstq >= STQ_FLUSH) {
                STQ_SUBMIT(gs, tex, (int)nstq);
                nstq = 0;
            }
            st->w_tris_textured++;
        } else {
            /* Texture not resident (VRAM budget): flat material colour. */
            const uint8_t *vc = bv[id[0]].c;
            uint64_t col = GS_SETREG_RGBAQ(clamp255(m->avg[0] * (vc[0] / 255.0f) * (shade256 * (1.0f / 256.0f))), clamp255(m->avg[1] * (vc[1] / 255.0f) * (shade256 * (1.0f / 256.0f))),
                                           clamp255(m->avg[2] * (vc[2] / 255.0f) * (shade256 * (1.0f / 256.0f))), 0x80, 0);
            for (int k = 1; k + 1 < n; k++) {
                gsKit_prim_triangle_3d(gs, sx[0], sy[0], iz[0], sx[k], sy[k], iz[k], sx[k + 1], sy[k + 1], iz[k + 1], col);
                st->draw_tris++;
            }
        }
        st->w_tris_drawn++;
        (*budget)--;
    }
    if (nstq)
        STQ_SUBMIT(gs, tex, (int)nstq);
    g_cyc_tri += ee_cycles() - c_b;
}

/* VU1 path helpers: the view and the GS state of one material, in the form vu1_world.c wants. */
static void vu_view(const View *v, Vu1View *o)
{
    o->pos[0] = v->pos.x; o->pos[1] = v->pos.y; o->pos[2] = v->pos.z;
    o->right[0] = v->right.x; o->right[1] = v->right.y; o->right[2] = v->right.z;
    o->up[0] = v->up.x; o->up[1] = v->up.y; o->up[2] = v->up.z;
    o->fwd[0] = v->fwd.x; o->fwd[1] = v->fwd.y; o->fwd[2] = v->fwd.z;
    o->fx = v->fx; o->fy = v->fy; o->cx = v->cx; o->cy = v->cy;
    o->near_z = NEAR_Z;
    o->zb = ZMAX * FAR_Z * NEAR_Z / (FAR_Z - NEAR_Z);       /* depth_to_z_inv(inv) = za + zb * inv */
    o->za = (float)ZOFF - ZMAX * NEAR_Z / (FAR_Z - NEAR_Z);
    o->guard_px = 1400.0f;
    o->world_scale = WORLD_SCALE;
}

static unsigned log2u(unsigned v) { return v > 1u ? 32u - (unsigned)__builtin_clz(v - 1u) : 0u; }   /* rounded up */

#define ALPHA_NORMAL GS_SETREG_ALPHA(0, 1, 0, 1, 0)       /* Cs * As + Cd * (1 - As) */
#define ALPHA_ADD GS_SETREG_ALPHA(0, 2, 2, 1, 0x80)        /* Cs + Cd (fixed alpha 1.0) */

static void vu_mat(const GSGLOBAL *gs, const GSTEXTURE *t, unsigned mat, float fx, int cls, int add, int zbias, Vu1Mat *m)
{
    m->tex0 = GS_SETREG_TEX0(t->Vram / 256, t->TBW, t->PSM, log2u(t->Width), log2u(t->Height), 1, 0, t->VramClut / 256, t->ClutPSM,
                             t->ClutStorageMode, 0, 1);
    if (g_mip_n[mat]) {
        /* LOD = log2(z) + K with K = density - log2(fx) (1/16 units, 12-bit signed): trilinear between the resident levels. */
        static float s_fx, s_log2fx;   /* one view per frame: take the logarithm once, not per batch */
        if (fx != s_fx) { s_fx = fx; s_log2fx = log2f(fx); }
        int k16 = (int)(16.0f * (g_mip_dens[mat] - s_log2fx) + 4096.5f) - 4096;
        if (k16 < -2048) k16 = -2048;
        if (k16 > 2047) k16 = 2047;
        m->tex1 = GS_SETREG_TEX1(0, g_mip_n[mat], 1, g_bilinear ? 4 : 5, 0, 0, k16 & 0xFFF);   /* MMIN: 4 bilinear, 5 trilinear */
    } else {
        m->tex1 = GS_SETREG_TEX1(1, 0, 1, 1, 0, 0, 0);
    }
    m->miptbp1 = g_mip_tbp[mat];
    m->clamp = GS_SETREG_CLAMP(0, 0, 0, 0, 0, 0);
    m->test = GS_SETREG_TEST(gs->Test->ATE, gs->Test->ATST, gs->Test->AREF, gs->Test->AFAIL, gs->Test->DATE, gs->Test->DATM, gs->Test->ZTE,
                             gs->Test->ZTST);
    m->alpha = add ? ALPHA_ADD : ALPHA_NORMAL;
    m->prim = 3u | 8u | 16u | (cls == 2 ? 64u : 0u);   /* triangle, gouraud, textured (STQ), alpha blend for decals */
    m->zbias = zbias;
    m->fade_a = 1.0f;
    m->fade_b = 0.0f;
    m->same = 0;
}

/* Switches an opaque or cut-out material to blending, so that a fade shows. `level` is the smallest fade of anything in the
 * batch: the cut-out test follows it down, otherwise the faded texels would fail it and the surface would vanish at half way. */
static void vu_mat_blend(const GSGLOBAL *gs, Vu1Mat *m, int cls, float level)
{
    m->prim |= 64u;
    m->alpha = ALPHA_NORMAL;
    if (cls == 0) {
        m->tex0 &= ~(1ULL << 34);   /* TCC off: the alpha is the vertex's, not whatever the opaque texture's palette holds */
    } else {
        const unsigned aref = (unsigned)(64.0f * level);
        m->test = GS_SETREG_TEST(gs->Test->ATE, gs->Test->ATST, aref ? aref : 1u, gs->Test->AFAIL, gs->Test->DATE, gs->Test->DATM, gs->Test->ZTE,
                                 gs->Test->ZTST);
    }
}

/* Camera depth of a world batch's box: its centre and how far the box reaches either side of it. */
static float batch_depth(const View *v, const RmsBatch *b, float *half)
{
    const float h = 0.5f * WORLD_SCALE;
    const float d[3] = { (b->mins[0] + b->maxs[0]) * h - v->pos.x, (b->mins[2] + b->maxs[2]) * h - v->pos.y, (b->mins[1] + b->maxs[1]) * h - v->pos.z };
    *half = h * (fabsf(v->fwd.x) * (b->maxs[0] - b->mins[0]) + fabsf(v->fwd.y) * (b->maxs[2] - b->mins[2]) + fabsf(v->fwd.z) * (b->maxs[1] - b->mins[1]));
    return d[0] * v->fwd.x + d[1] * v->fwd.y + d[2] * v->fwd.z;
}

/* ------------------------------------------------------------------ what stands in front of a player
 * Distant surfaces and props are dropped to save time. One that stands between the camera and a player is drawn all the same,
 * so that the depth test hides exactly the part of the body behind it. */
#define WATCH_MAX 32u
#define WATCH_BEHIND 0.4f            /* metres: what lies this close behind the middle of a body is not in front of it */
static float g_watch_at[WATCH_MAX][3];   /* scene space */
static float g_watch_ext[WATCH_MAX][3];  /* half size of the body's box, scene axes */
/* This frame, per player: the line of sight (from the camera to the body's middle), its squared length, how far along it counts, the
 * body's larger half size, and a box (relative to the camera) around everything that line of sight as thick as the body can touch. */
typedef struct { float d[3], dd, te, ext, lo[3], hi[3]; } Watch;
static Watch g_watch[WATCH_MAX];
static float g_watch_lo[3], g_watch_hi[3];   /* around all of those boxes: most of what is tested is nowhere near any of them */
#define WATCH_SLACK 0.01f                    /* metres: the boxes must never be the stricter test */
static unsigned g_nwatch;

void scene_watch_players(const float (*feet)[3], const uint8_t *lying, unsigned n)
{
    g_nwatch = n < WATCH_MAX ? n : WATCH_MAX;
    for (unsigned i = 0; i < g_nwatch; i++) {
        g_watch_at[i][0] = feet[i][0] * WORLD_SCALE;
        g_watch_at[i][1] = (feet[i][2] + (lying[i] ? 12.0f : 34.0f)) * WORLD_SCALE;
        g_watch_at[i][2] = feet[i][1] * WORLD_SCALE;
        /* standing or crouching: about 0.5 m across, 1 m up; lying (prone or dead): 1.3 m along, half a metre up */
        g_watch_ext[i][0] = g_watch_ext[i][2] = lying[i] ? 1.3f : 0.5f;
        g_watch_ext[i][1] = lying[i] ? 0.5f : 1.0f;
    }
}

/* The part of the line of sight that counts: from the camera to just short of the back of the body. */
static float watch_end(const float d[3])
{
    const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    return len > WATCH_BEHIND ? 1.0f - WATCH_BEHIND / len : 0.0f;
}

static void watch_setup(const View *v)
{
    for (int a = 0; a < 3; a++) { g_watch_lo[a] = 1e30f; g_watch_hi[a] = -1e30f; }
    for (unsigned i = 0; i < g_nwatch; i++) {
        Watch *w = &g_watch[i];
        w->d[0] = g_watch_at[i][0] - v->pos.x;
        w->d[1] = g_watch_at[i][1] - v->pos.y;
        w->d[2] = g_watch_at[i][2] - v->pos.z;
        w->dd = w->d[0] * w->d[0] + w->d[1] * w->d[1] + w->d[2] * w->d[2];
        w->te = watch_end(w->d);
        w->ext = fmaxf(g_watch_ext[i][0], g_watch_ext[i][1]);
        for (int a = 0; a < 3; a++) {
            const float end = w->d[a] * w->te, grow = w->ext + WATCH_SLACK;
            w->lo[a] = (end < 0.0f ? end : 0.0f) - grow;
            w->hi[a] = (end > 0.0f ? end : 0.0f) + grow;
            if (w->lo[a] < g_watch_lo[a]) g_watch_lo[a] = w->lo[a];
            if (w->hi[a] > g_watch_hi[a]) g_watch_hi[a] = w->hi[a];
        }
    }
}

/* 1 if the box (x0, y0, z0)..(x1, y1, z1) overlaps the box lo..hi. */
static inline int watch_touch(const float lo[3], const float hi[3], float x0, float y0, float z0, float x1, float y1, float z1)
{
    return x0 <= hi[0] && x1 >= lo[0] && z0 <= hi[2] && z1 >= lo[2] && y0 <= hi[1] && y1 >= lo[1];
}

/* 0 when no line of sight can touch the sphere: the cheap part of covers_player. */
static inline int watch_near(float x, float y, float z, float r)
{
    return g_nwatch && watch_touch(g_watch_lo, g_watch_hi, x - r, y - r, z - r, x + r, y + r, z + r);
}

/* 1 if the sphere (centre relative to the camera) touches a line of sight to one of the players, which is as thick as the body. */
static int covers_player(float x, float y, float z, float r)
{
    if (!watch_near(x, y, z, r)) return 0;
    for (unsigned i = 0; i < g_nwatch; i++) {
        const Watch *w = &g_watch[i];
        if (!watch_touch(w->lo, w->hi, x - r, y - r, z - r, x + r, y + r, z + r)) continue;
        const float *d = w->d;
        float t = w->dd > 1e-4f ? (x * d[0] + y * d[1] + z * d[2]) / w->dd : 0.0f;
        t = t < 0.0f ? 0.0f : (t > w->te ? w->te : t);
        const float px = x - d[0] * t, py = y - d[1] * t, pz = z - d[2] * t;
        const float reach = r + w->ext;
        if (px * px + py * py + pz * pz <= reach * reach) return 1;
    }
    return 0;
}

/* The same for a box (scene space, relative to the camera): the line of sight against the box grown by the body's half size. */
static int box_covers_player(const float lo[3], const float hi[3])
{
    if (!g_nwatch || !watch_touch(g_watch_lo, g_watch_hi, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2])) return 0;
    for (unsigned i = 0; i < g_nwatch; i++) {
        if (!watch_touch(g_watch[i].lo, g_watch[i].hi, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2])) continue;
        const float *d = g_watch[i].d;
        float t0 = 0.0f, t1 = g_watch[i].te;
        int hit = 1;
        for (int a = 0; a < 3 && hit; a++) {
            const float mn = lo[a] - g_watch_ext[i][a], mx = hi[a] + g_watch_ext[i][a];
            if (fabsf(d[a]) < 1e-6f) { hit = mn <= 0.0f && 0.0f <= mx; continue; }
            float ta = mn / d[a], tb = mx / d[a];
            if (ta > tb) { const float s = ta; ta = tb; tb = s; }
            if (ta > t0) t0 = ta;
            if (tb < t1) t1 = tb;
            hit = t0 <= t1;
        }
        if (hit) return 1;
    }
    return 0;
}

static int batch_covers_player(const View *v, const RmsBatch *b)
{
    if (!g_nwatch) return 0;
    const float h = WORLD_SCALE;
    const float lo[3] = { b->mins[0] * h - v->pos.x, b->mins[2] * h - v->pos.y, b->mins[1] * h - v->pos.z };
    const float hi[3] = { b->maxs[0] * h - v->pos.x, b->maxs[2] * h - v->pos.y, b->maxs[1] * h - v->pos.z };
    return box_covers_player(lo, hi);
}

/* ------------------------------------------------------------------ props
 * One mesh per model, drawn once per placement through the same VU1 path as the world: instead of moving the mesh, the camera is
 * moved into the model's space, so the batch constants carry the placement. */
#define PROP_VIS_MAX 1024u         /* placements considered per frame */
#define PROP_FRAME_TRIS 6000u     /* triangles (before back-face culling) spent on props per frame, nearest first */
#define PROP_MIN_SIZE 0.022f       /* bounding radius over distance: smaller props are not drawn */
#define PROP_EE_TRIS 400u          /* triangles per frame the EE may clip for props straddling the near plane */

static float (*g_isph)[4];         /* scene-space bounding sphere of every placement */
#if PROP_VIS_MAX > MAX_VIS
#error "Prop sort must fit the world sort scratch"
#endif
static Vis *g_pvis;
static unsigned g_npsel;
#define PROP_FADE_STEP 24          /* of 255 per frame: about a third of a second */
#define PROP_SIZE_KEEP 0.8f        /* a prop is still tracked (and can finish fading out) down to this part of PROP_MIN_SIZE */
static uint8_t *g_pfade;           /* per placement: how visible it is, 0..255 */
static uint16_t *g_pseen;          /* per placement: the last frame it was in view */
static uint16_t g_pframe;
static uint32_t g_prop_cyc;

static int props_init(Arena *perm, const Rms *r)
{
    g_npsel = 0;
    g_isph = NULL;
    if (!r->n_inst) return 1;
    g_isph = (float (*)[4])arena_alloc(perm, sizeof(float) * 4 * r->n_inst, 16);
    g_pvis = (Vis *)arena_alloc(perm, sizeof(Vis) * PROP_VIS_MAX, 16);
    g_pfade = (uint8_t *)arena_alloc(perm, r->n_inst, 16);
    g_pseen = (uint16_t *)arena_alloc(perm, sizeof(uint16_t) * r->n_inst, 16);
    if (!g_isph || !g_pvis || !g_pfade || !g_pseen) { g_isph = NULL; return 0; }
    memset(g_pfade, 0, r->n_inst);
    memset(g_pseen, 0, sizeof(uint16_t) * r->n_inst);
    g_pframe = 1;
    for (uint32_t i = 0; i < r->n_inst; i++) {
        const RmsInst *in = &r->inst[i];
        const RmsProp *p = &r->props[in->model];
        float w[3], s2 = 0.0f;
        for (int k = 0; k < 3; k++) {
            w[k] = in->origin[k];
            for (int a = 0; a < 3; a++) w[k] += p->centre[a] * (float)in->axis[a][k] * (1.0f / RMS_INST_AXIS_ONE);
            s2 += (float)in->axis[0][k] * (float)in->axis[0][k];
        }
        world_to_scene(w, g_isph[i]);
        g_isph[i][3] = p->radius * sqrtf(s2) * (1.0f / RMS_INST_AXIS_ONE) * WORLD_SCALE;
    }
    printf("scene: %u props, %u models\n", (unsigned)r->n_inst, (unsigned)r->n_props);
    return 1;
}

/* Which placements are drawn this frame: in view, large enough on screen, nearest first until the triangle budget is spent. */
static void props_cull(const View *v, const Rms *r, float nx, float ny, const uint8_t *seen, Vis *scratch)
{
    g_npsel = 0;
    g_prop_cyc = 0;
    if (!g_isph || !g_vu_ok || vu1_fault()) return;
    const uint32_t t0 = ee_cycles();
    unsigned n = 0;
    for (uint32_t i = 0; i < r->n_inst && n < PROP_VIS_MAX; i++) {
        if (seen && !rms_vis_bit(seen, r->n_world_batches + i)) continue;   /* behind walls from here */
        const float rad = g_isph[i][3];
        const float dx = g_isph[i][0] - v->pos.x, dy = g_isph[i][1] - v->pos.y, dz = g_isph[i][2] - v->pos.z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        const int small = rad * rad * g_zoom * g_zoom < d2 * (PROP_MIN_SIZE * PROP_MIN_SIZE * PROP_SIZE_KEEP * PROP_SIZE_KEEP);
        if (small && !watch_near(dx, dy, dz, rad)) continue;   /* small and in nobody's way */
        const float lim = WORLD_DRAW_DIST + rad;
        if (d2 > lim * lim) continue;
        const float cz = dx * v->fwd.x + dy * v->fwd.y + dz * v->fwd.z;
        if (cz + rad < NEAR_Z) continue;
        const float cx = dx * v->right.x + dy * v->right.y + dz * v->right.z;
        if (v->gx * cz - cx < -rad * nx || v->gx * cz + cx < -rad * nx) continue;
        const float cy = dx * v->up.x + dy * v->up.y + dz * v->up.z;
        if (v->gy * cz - cy < -rad * ny || v->gy * cz + cy < -rad * ny) continue;
        if (small && !covers_player(dx, dy, dz, rad)) continue;
        g_pvis[n].key = d2 / (rad * rad + 0.01f);   /* smallest = largest on screen */
        g_pvis[n].batch = (uint16_t)i;
        g_pvis[n].cls = rad * rad * g_zoom * g_zoom >= d2 * (PROP_MIN_SIZE * PROP_MIN_SIZE); g_pvis[n].sk = 0;   /* cls: large enough to be wanted */
        n++;
    }
    sort_by_key(g_pvis, scratch, n);
    /* A placement that was in view last frame fades towards drawn or not drawn; one that has just come into view is shown as it
     * should be at once, so that turning round does not make everything fade in. */
    const uint16_t last = g_pframe++;
    unsigned tris = 0, fading = 0;
    const unsigned prop_cap = PROP_FRAME_TRIS - (unsigned)(press_now() * (float)PRESS_PROP_TRIS_DROP);
    for (unsigned k = 0; k < n; k++) {
        const unsigned i = g_pvis[k].batch;
        const RmsProp *p = &r->props[r->inst[i].model];
        unsigned t = 0;
        for (unsigned b = 0; b < p->n_batches; b++) t += r->batches[p->first_batch + b].n_indices / 3;
        int want = g_pvis[k].cls && tris + t <= prop_cap, cover = 0;
        if (!want && g_nwatch)   /* in front of a player: drawn at once, outside the budget */
            cover = covers_player(g_isph[i][0] - v->pos.x, g_isph[i][1] - v->pos.y, g_isph[i][2] - v->pos.z, g_isph[i][3]);
        if (cover) want = 1;
        int f = cover ? 255 : g_pseen[i] == last ? g_pfade[i] : (want ? 255 : 0);
        f += want ? PROP_FADE_STEP : -PROP_FADE_STEP;
        f = f < 0 ? 0 : (f > 255 ? 255 : f);
        g_pfade[i] = (uint8_t)f;
        g_pseen[i] = g_pframe;
        if (cover) {}
        else if (want) tris += t;
        else if (f == 0 || fading + t > prop_cap / 4u) continue;
        else fading += t;
        g_pvis[g_npsel++] = g_pvis[k];
    }
    g_prop_cyc += ee_cycles() - t0;
}

/* The camera as seen from the placement's model space. */
static View prop_view(const View *v, const RmsInst *in)
{
    float col[3][3];   /* scene-space images of the model's scene axes (x, z, y) */
    static const int model_axis[3] = { 0, 2, 1 };
    for (int c = 0; c < 3; c++) {
        const int16_t *a = in->axis[model_axis[c]];
        col[c][0] = (float)a[0] * (1.0f / RMS_INST_AXIS_ONE);
        col[c][1] = (float)a[2] * (1.0f / RMS_INST_AXIS_ONE);
        col[c][2] = (float)a[1] * (1.0f / RMS_INST_AXIS_ONE);
    }
    float o[3];
    world_to_scene(in->origin, o);
    const float d[3] = { v->pos.x - o[0], v->pos.y - o[1], v->pos.z - o[2] };
    const float inv = 1.0f / (col[0][0] * col[0][0] + col[0][1] * col[0][1] + col[0][2] * col[0][2] + 1e-12f);
    View out = *v;
    float *pos = &out.pos.x;
    for (int c = 0; c < 3; c++) pos[c] = (col[c][0] * d[0] + col[c][1] * d[1] + col[c][2] * d[2]) * inv;
    const V3 *row[3] = { &v->right, &v->up, &v->fwd };
    V3 *dst[3] = { &out.right, &out.up, &out.fwd };
    for (int k = 0; k < 3; k++) {
        float *q = &dst[k]->x;
        for (int c = 0; c < 3; c++) q[c] = col[c][0] * row[k]->x + col[c][1] * row[k]->y + col[c][2] * row[k]->z;
    }
    return out;
}

/* EE cycles this frame spent inside vu1_send, so that the parts that can overflow a chain do not count them twice. */
static uint32_t send_cycles(void) { return perf_pending(PERF_WAIT_DMA) + perf_pending(PERF_FLUSH) + perf_pending(PERF_WAIT_VU); }

/* Sends what has been queued for the EE's triangles and then the VU1 chain, once the chain before it has been drawn. */
static void chain_send(GSGLOBAL *gs)
{
    vu1_wait(PERF_WAIT_VU);
    gsKit_queue_exec(gs);
    vu1w_submit();
    if (!g_fix_overlap) vu1_wait(PERF_WAIT_VU);
}

/* The chain being built is full: send it, wait for it, and start another from the beginning. */
static void chain_next(GSGLOBAL *gs)
{
    chain_send(gs);
    vu1_wait(PERF_WAIT_VU);
    vu1w_begin();
}

/* The selected props' surfaces of one draw class, into the pass's VU1 chain. */
static void props_pass(GSGLOBAL *gs, const View *v, const Rms *r, SceneStats *st, int cls, unsigned *ee_budget)
{
    const uint32_t t0 = ee_cycles(), clip0 = g_cyc_xform + g_cyc_tri, sent0 = send_cycles();
    for (unsigned k = 0; k < g_npsel; k++) {
        const RmsInst *in = &r->inst[g_pvis[k].batch];
        const RmsProp *p = &r->props[in->model];
        int ready = 0;
        View pv;
        Vu1View vv;
        for (unsigned b = 0; b < p->n_batches; b++) {
            const uint32_t bi = p->first_batch + b;
            const RmsBatch *bt = &r->batches[bi];
            const uint32_t mf = r->materials[bt->material].flags;
            const int c = (mf & (RMS_MF_DECAL | RMS_MF_BLEND)) ? 2 : ((mf & RMS_MF_ATEST) ? 1 : 0);
            if (c != cls || !g_mtex[bt->material].Vram) continue;
            if (!ready) { pv = prop_view(v, in); vu_view(&pv, &vv); ready = 1; }
            Vu1Mat vm;
            vu_mat(gs, &g_mtex[bt->material], bt->material, v->fx, cls, (mf & RMS_MF_ADD) != 0, 0, &vm);
            const float level = (float)g_pfade[g_pvis[k].batch] * (1.0f / 255.0f);
            if (level < 1.0f) {
                vm.fade_a = level;
                if (cls != 2) vu_mat_blend(gs, &vm, cls, level);
                else if (mf & RMS_MF_ADD) vm.alpha = GS_SETREG_ALPHA(0, 2, 2, 1, (unsigned)(128.0f * level));
            }
            if (!vu1w_add_batch(&vv, r, bi, &vm)) {   /* the chain is full: draw it and start another */
                chain_next(gs);
                if (!vu1w_add_batch(&vv, r, bi, &vm)) continue;
            }
            if (!vu1w_batch_safe(&vv, bt) && *ee_budget) {
                g_fade_a = vm.fade_a; g_fade_b = 0.0f;
                draw_batch(gs, &pv, r, bt, st, ee_budget, 0, 1, NULL, 0);
                g_fade_a = 1.0f;
            }
        }
    }
    g_prop_cyc += ee_cycles() - t0 - (g_cyc_xform + g_cyc_tri - clip0) - (send_cycles() - sent0);   /* those are shown on their own */
}

static int cull_cmp(const void *a, const void *b)
{
    uint32_t x, y;
    memcpy(&x, &((const CullRec *)a)->weight, 4);
    memcpy(&y, &((const CullRec *)b)->weight, 4);
    return (x > y) - (x < y);
}

static uint32_t spread_bits(uint32_t v)   /* 10 bits to the even positions */
{
    uint32_t r = 0;
    for (unsigned i = 0; i < 10; i++) r |= ((v >> i) & 1u) << (2u * i);
    return r;
}

static int cull_init(Arena *perm, const Rms *r)
{
    g_ncull = r->n_world_batches;
    g_cull = (CullRec *)arena_alloc(perm, sizeof(CullRec) * (g_ncull ? g_ncull : 1), 16);
    g_csph = (float (*)[4])arena_alloc(perm, sizeof(float) * 4 * (g_ncull / CULL_CLUSTER + 1), 16);
    g_wfade = (uint8_t *)arena_alloc(perm, r->n_batches ? r->n_batches : 1, 16);
    if (!g_cull || !g_csph || !g_wfade) { g_ncull = 0; return 0; }
    memset(g_wfade, 0, r->n_batches);
    g_solid_max = SOLID_BATCH_MAX;
    g_solid_tris_max = SOLID_TRIS_MAX;
    g_last_solid_tris = 0;
    for (uint32_t bi = 0; bi < g_ncull; bi++) {
        const RmsBatch *b = &r->batches[bi];
        const uint32_t mf = r->materials[b->material].flags;
        CullRec *q = &g_cull[bi];
        float mn[3], mx[3];
        world_to_scene(b->mins, mn);
        world_to_scene(b->maxs, mx);
        const float hx = (mx[0] - mn[0]) * 0.5f, hy = (mx[1] - mn[1]) * 0.5f, hz = (mx[2] - mn[2]) * 0.5f;
        q->x = (mn[0] + mx[0]) * 0.5f; q->y = (mn[1] + mx[1]) * 0.5f; q->z = (mn[2] + mx[2]) * 0.5f;
        q->r = sqrtf(hx * hx + hy * hy + hz * hz);
        q->batch = (uint16_t)bi;
        q->cls = (mf & (RMS_MF_DECAL | RMS_MF_BLEND)) ? 2 : ((mf & RMS_MF_ATEST) ? 1 : 0);
        q->sk = (uint8_t)(mf >> RMS_MF_SORT_SHIFT);
        /* position on the curve over the ground plane (4 m cells), held in 'weight' until the records are sorted */
        const int cx = (int)(q->x * 0.25f) + 512, cz = (int)(q->z * 0.25f) + 512;
        const uint32_t code = spread_bits((uint32_t)(cx < 0 ? 0 : (cx > 1023 ? 1023 : cx))) |
                              (spread_bits((uint32_t)(cz < 0 ? 0 : (cz > 1023 ? 1023 : cz))) << 1);
        memcpy(&q->weight, &code, 4);
    }
    qsort(g_cull, g_ncull, sizeof g_cull[0], cull_cmp);
    for (unsigned i = 0; i < g_ncull; i++)
        g_cull[i].weight = 1.0f / sqrtf((float)(r->batches[g_cull[i].batch].n_indices / 3) + 8.0f);
    for (unsigned c0 = 0; c0 < g_ncull; c0 += CULL_CLUSTER) {
        const unsigned end = c0 + CULL_CLUSTER < g_ncull ? c0 + CULL_CLUSTER : g_ncull;
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
        for (unsigned i = c0; i < end; i++) {
            const float *p = &g_cull[i].x;
            for (int k = 0; k < 3; k++) {
                if (p[k] - g_cull[i].r < lo[k]) lo[k] = p[k] - g_cull[i].r;
                if (p[k] + g_cull[i].r > hi[k]) hi[k] = p[k] + g_cull[i].r;
            }
        }
        float *s = g_csph[c0 / CULL_CLUSTER], rad = 0.0f;
        for (int k = 0; k < 3; k++) s[k] = (lo[k] + hi[k]) * 0.5f;
        for (unsigned i = c0; i < end; i++) {
            const float dx = g_cull[i].x - s[0], dy = g_cull[i].y - s[1], dz = g_cull[i].z - s[2];
            const float d = sqrtf(dx * dx + dy * dy + dz * dz) + g_cull[i].r;
            if (d > rad) rad = d;
        }
        s[3] = rad;
    }
    return 1;
}

/* A bounding sphere (x, y, z, r) against the view volume and the draw distance: 0 outside, 1 partly inside, 2 wholly inside. */
static inline int sphere_in_view(const View *v, const float *s, float nx, float ny)
{
    const float x = s[0] - v->pos.x, y = s[1] - v->pos.y, z = s[2] - v->pos.z, r = s[3];
    const float cz = x * v->fwd.x + y * v->fwd.y + z * v->fwd.z;
    if (cz + r < NEAR_Z) return 0;
    const float d2 = x * x + y * y + z * z, lim = WORLD_DRAW_DIST + r;
    if (d2 > lim * lim) return 0;
    const float cx = x * v->right.x + y * v->right.y + z * v->right.z;
    const float sx0 = v->gx * cz - cx, sx1 = v->gx * cz + cx;
    if (sx0 < -r * nx || sx1 < -r * nx) return 0;
    const float cy = x * v->up.x + y * v->up.y + z * v->up.z;
    const float sy0 = v->gy * cz - cy, sy1 = v->gy * cz + cy;
    if (sy0 < -r * ny || sy1 < -r * ny) return 0;
    const float far_in = WORLD_DRAW_DIST - r;
    return cz - r >= NEAR_Z && sx0 >= r * nx && sx1 >= r * nx && sy0 >= r * ny && sy1 >= r * ny && far_in > 0.0f && d2 <= far_in * far_in ? 2 : 1;
}

/* The opaque pass is handed to VU1 in pieces while the EE is still building it, so that the two work at the same time: a piece
 * of at least this many chain entries goes out whenever VU1 has finished the one before. */
#ifndef COD4PS2_SPLIT_TAGS
#define COD4PS2_SPLIT_TAGS 300u
#endif

static void world_draw(GSGLOBAL *gs, const Camera *c, SceneStats *st)
{
    View v;
    view_setup(&v, c);
    const Rms *r = g_rms;
    const uint32_t c_start = ee_cycles();
    g_cyc_list = 0;
    g_cyc_xform = g_cyc_tri = g_cyc_vu = g_cyc_add = 0;
    vu1w_stats_reset();
    Vu1View vv;
    vu_view(&v, &vv);
    /* Prop batches have no clusters. Only the world needs these constants. */
    vv.tx = vv.cx / vv.fx;
    vv.ty = vv.cy / vv.fy;
    vv.nx = sqrtf(1.0f + vv.tx * vv.tx);
    vv.ny = sqrtf(1.0f + vv.ty * vv.ty);
    gsKit_set_clamp(gs, GS_CMODE_REPEAT);   /* world surfaces tile their textures (UVs reach +-100); gsKit's default clamps */
    st->w_batches_in_view = st->w_batches_drawn = st->w_tris_drawn = st->w_tris_over_budget = st->w_tris_atest = st->w_tris_decal = st->w_tris_backface = 0;
    st->w_tour_index = g_tour_i;
    st->w_tour_on = g_tour_on;
    st->w_walk = g_walk;
    st->w_tex_resident = g_tex_resident;
    st->w_tex_total = g_tex_total;
    st->w_tris_textured = 0;

    /* 1. Batch-level cull: what is behind walls from this part of the map (precalculated, if the pack has it), then bounding
     * sphere against the view volume and draw distance, whole clusters first. */
    const uint8_t *seen = rms_vis_row(r, v.pos.x * (1.0f / WORLD_SCALE), v.pos.z * (1.0f / WORLD_SCALE), v.pos.y * (1.0f / WORLD_SCALE));
    static Vis vis[MAX_VIS], vis_tmp[MAX_VIS];   /* 64 KiB each: too big for the stack */
    unsigned nvis = 0;
    const float nx = sqrtf(1.0f + v.gx * v.gx), ny = sqrtf(1.0f + v.gy * v.gy);   /* plane normal lengths */
    const float layer_end = g_layer_end * g_zoom, layer_b = 1.0f / (layer_end * LAYER_FADE_PART), layer_a = layer_end * layer_b;
    const float cut_start = CUTOUT_DRAW_DIST * g_zoom, cut_end = CUTOUT_FADE_END * g_zoom;
    const float cut_b = 1.0f / (cut_end - cut_start), cut_a = cut_end * cut_b;
    watch_setup(&v);
    for (unsigned c0 = 0; c0 < g_ncull; c0 += CULL_CLUSTER) {
        const int where = sphere_in_view(&v, g_csph[c0 / CULL_CLUSTER], nx, ny);
        if (!where) continue;
        const unsigned end = c0 + CULL_CLUSTER < g_ncull ? c0 + CULL_CLUSTER : g_ncull;
        for (unsigned i = c0; i < end && nvis < MAX_VIS; i++) {
            const CullRec *q = &g_cull[i];
            if (seen && !rms_vis_bit(seen, q->batch)) continue;
            if (where != 2 && !sphere_in_view(&v, &q->x, nx, ny)) continue;
            const float ctr[3] = { q->x - v.pos.x, q->y - v.pos.y, q->z - v.pos.z };
            const float d2 = ctr[0] * ctr[0] + ctr[1] * ctr[1] + ctr[2] * ctr[2];
            /* Cost-aware nearest-first: squared distance to the bounding sphere over the square root of the triangle count, so a dense
             * object does not starve large, cheap surfaces (the ground) of budget. */
            const float dd = d2 - q->r * q->r > 0 ? d2 - q->r * q->r : 0;
            /* Alpha-tested cut-outs (fences, foliage) are point-minified without mip levels, so far away they alias into
             * shimmering dots as the camera moves; they fade out and are not drawn beyond CUTOUT_FADE_END. Blended layers likewise
             * end at layer_end. Both ends are depths, as the fade is, so what is skipped here is already invisible. */
            if (q->cls != 0) {
                const float nearest = ctr[0] * v.fwd.x + ctr[1] * v.fwd.y + ctr[2] * v.fwd.z - q->r;
                if (nearest > (q->cls == 1 ? cut_end : layer_end) && !(q->cls == 1 && covers_player(ctr[0], ctr[1], ctr[2], q->r))) continue;
            }
            vis[nvis].key = (dd + 1.0f) * q->weight;
            vis[nvis].batch = q->batch;
            vis[nvis].cls = q->cls;
            vis[nvis].sk = q->sk;
            nvis++;
        }
    }
    st->w_batches_in_view = nvis;
#ifdef COD4PS2_DEV
    const uint32_t sort_start = ee_cycles();
#endif
    sort_by_key(vis, vis_tmp, nvis);
#ifdef COD4PS2_DEV
    perf_add(PERF_SORT, ee_cycles() - sort_start);
#endif
    props_cull(&v, r, nx, ny, seen, vis_tmp);
    const uint32_t prop_cull_cyc = g_prop_cyc;   /* inside the cull time below */
    unsigned prop_ee = PROP_EE_TRIS;
    st->w_cyc_cull = ee_cycles() - c_start;

    /* 2. Three passes over the sorted batches: opaque, alpha-tested cut-outs, then blended decals. Each pass spends from the shared
     * triangle budget; cut-outs and decals are reserved a share so a dense opaque scene cannot starve them. */
    const unsigned total = WORLD_EE_TRIS;
    st->w_budget = total;
    unsigned left = total;
    const int saved_alpha = gs->PrimAlphaEnable;
    const GSTEST saved_test = *gs->Test;
    for (int cls = 0; cls < 3; cls++) {
        unsigned cap = cls == 0 ? (total * 70u) / 100u : (cls == 1 ? left * 40u / 100u : left);
        if (cap > left) cap = left;
        unsigned pass_budget = cap;
        if (cls == 1) {
            gs->Test->ATST = 5;     /* GEQUAL: palette alpha 0x80 = opaque, cut-out holes are 0 */
            gs->Test->AREF = 0x40;
            gs->Test->AFAIL = 0;
            gsKit_set_test(gs, GS_ATEST_ON);
        } else if (cls == 2) {
            /* Blended surfaces test depth but must not write it: players, markers and flashes are drawn afterwards, and a faint
             * glow or glass quad that wrote depth made everyone behind it invisible. "Never pass, keep the colour" does that. */
            gs->Test->ATE = 1;
            gs->Test->ATST = 0;    /* never */
            gs->Test->AFAIL = 1;   /* write the frame buffer only */
            gsKit_set_test(gs, 0);
            gs->PrimAlphaEnable = GS_SETTING_ON;
            gsKit_set_primalpha(gs, ALPHA_NORMAL, 0);
        }
        /* Which batches of this class to draw. Opaque and cut-out: nearest-first by the cost-aware key. Blended: the same
         * choice, but then drawn in sort-key order so overlapping decals layer correctly. */
        /* Both distance sorts are done. Reuse their scratch for this class only. */
        Vis *sel = vis_tmp;
        unsigned nsel = 0, layer_tris = 0, solid = 0, fading = 0, solid_tris = 0;
        const unsigned seen_last = g_wframe;
        if (cls == 0) g_wframe = g_wframe % 15u + 1u;
        for (unsigned vi = 0; vi < nvis; vi++) {
            if (vis[vi].cls != cls)
                continue;
            if (cls == 0) {
                const unsigned bi = vis[vi].batch, old = g_wfade[bi];
                const unsigned bt = r->batches[bi].n_indices / 3u;
                const int within = solid < g_solid_max && solid_tris + bt <= g_solid_tris_max;
                const int cover = !within && batch_covers_player(&v, &r->batches[bi]);
                const int want = within || cover;
                /* just come into view: shown as it should be at once, so that turning round does not fade everything in */
                int level = seen_last && (old >> 4) == seen_last ? (int)(old & 15u) : (want ? 15 : 0);
                level = cover ? 15 : level + (want ? 2 : -2);
                level = level < 0 ? 0 : (level > 15 ? 15 : level);
                g_wfade[bi] = (uint8_t)((g_wframe << 4) | (unsigned)level);
                if (within) { solid++; solid_tris += bt; }
                else if (cover) {}
                else if (level == 0 || fading >= SOLID_FADING_MAX) {
                    st->w_tris_over_budget += r->batches[bi].n_indices / 3;
                    continue;
                } else fading++;
            }
            if (cls == 2) {
                if (nsel >= LAYER_BATCH_MAX) break;   /* nearest first */
                layer_tris += r->batches[vis[vi].batch].n_indices / 3;
            }
            sel[nsel++] = vis[vi];
        }
        if (cls == 0) g_last_solid_tris = solid_tris;
        if (cls == 2) {   /* move the end of the layers slowly towards what the target allows */
            const float pr = press_now();
            const unsigned target = LAYER_TRIS_TARGET - (unsigned)(pr * (float)PRESS_LAYER_TRIS_DROP);
            const float end_max = LAYER_END_MAX - pr * PRESS_LAYER_END_DROP;
            if (layer_tris > target || nsel > LAYER_BATCH_TARGET) g_layer_end -= 0.6f;
            else if (layer_tris < target * 4u / 5u && nsel < LAYER_BATCH_TARGET * 4u / 5u) g_layer_end += 0.25f;
            if (g_layer_end < LAYER_END_MIN) g_layer_end = LAYER_END_MIN;
            if (g_layer_end > end_max) g_layer_end = end_max;
        }
        /* Sort-key order, then file order within a key: coplanar decals of one key must stack the same way from every position
         * (ordering them by distance made them swap as the camera moved). */
        if (cls == 2) {
            /* Final class: the source list is dead after selection. The odd pass count
             * leaves the result in vis, ready for drawing without a copy back. */
            sort_layers(sel, vis, nsel);
            sel = vis;
        } else if (g_fix_setup) {
            if (g_fix_sort) group_materials_chained(sel, nsel, r);
            else group_materials(sel, nsel, r);
        }
        /* Only opaque surfaces may be split: among them the depth test makes the draw order immaterial. */
        const int split = cls == 0 && g_fix_overlap && COD4PS2_SPLIT_TAGS;
        if (split) {
            /* What is queued already (the clear) goes first. The EE's own triangles are queued from here on, behind the state
             * they need, and are sent while VU1 is idle between two pieces. */
            vu1_wait(PERF_WAIT_VU);
            gsKit_queue_exec(gs);
            gsKit_set_clamp(gs, GS_CMODE_REPEAT);
            gsKit_set_test(gs, 0);
            gsKit_set_primalpha(gs, ALPHA_NORMAL, 0);
        }
        vu1w_begin();
        Vu1Mat made;            /* the setup of material made_for, before any fading */
        unsigned made_for = 0xFFFFFFFFu;
        for (unsigned si = 0; si < nsel; si++) {
            /* Asking whether VU1 is idle reads five hardware registers: every fourth batch is often enough. */
            if (split && (si & 3u) == 0 && vu1w_pending_tags() >= COD4PS2_SPLIT_TAGS && vu1_idle()) {
                vu1w_submit();
                vu1w_begin();
            }
            const RmsBatch *b = &r->batches[sel[si].batch];
            int partial = 0;
            if (g_vu_ok && !vu1_fault() && g_mtex[b->material].Vram) {
                Vu1Mat vm;
                const int add = (r->materials[b->material].flags & RMS_MF_ADD) != 0;
                if (g_fix_sort && b->material == made_for) {
                    vm = made;
                } else {
                    vu_mat(gs, &g_mtex[b->material], b->material, v.fx, cls, add, cls == 2 ? decal_zbias(&r->materials[b->material]) : 0, &vm);
                    vm.same = (uint32_t)b->material + 1u;   /* cleared below if a fade changes it */
                    made = vm;
                    made_for = b->material;
                }
                if (cls == 0 && (g_wfade[sel[si].batch] & 15u) < 15u) {
                    vm.same = 0;
                    vm.fade_a = (float)(g_wfade[sel[si].batch] & 15u) * (1.0f / 15.0f);
                    vu_mat_blend(gs, &vm, 0, vm.fade_a);
                }
                if (cls != 0) {
                    float half;
                    const float depth = batch_depth(&v, b, &half);
                    const float fa = cls == 1 ? cut_a : layer_a, fb = cls == 1 ? cut_b : layer_b;
                    const float level = fade_at(fa, fb, depth + half);   /* the faintest point of the batch */
                    if (level < 1.0f && !(cls == 1 && batch_covers_player(&v, b))) {
                        vm.same = 0;
                        if (add) {
                            vm.alpha = GS_SETREG_ALPHA(0, 2, 2, 1, (unsigned)(128.0f * fade_at(fa, fb, depth)));   /* glows ignore vertex alpha */
                        } else {
                            vm.fade_a = fa; vm.fade_b = fb;
                            if (cls == 1) vu_mat_blend(gs, &vm, cls, level);
                        }
                    }
                }
                const uint32_t ta_ = ee_cycles();
                uint32_t sending_ = 0;
                int added_ = vu1w_add_batch(&vv, r, sel[si].batch, &vm);
                if (!added_) {   /* the chain is full: draw it and start another (handing the rest to the EE overran its packet buffer) */
                    const uint32_t sent_ = send_cycles();
                    chain_next(gs);
                    sending_ = send_cycles() - sent_;
                    added_ = vu1w_add_batch(&vv, r, sel[si].batch, &vm);
                }
                g_fade_a = vm.fade_a; g_fade_b = vm.fade_b;
                g_cyc_add += ee_cycles() - ta_ - sending_;
                if (added_) {
                    const unsigned nt = b->n_indices / 3;
                    st->w_batches_drawn++;
                    if (cls == 1) st->w_tris_atest += nt;
                    if (cls == 2) st->w_tris_decal += nt;
                    if (vu1w_last_batch_safe(&vv, b)) continue;
                    partial = 1;   /* straddles the near plane / guard band: the VU1 dropped those triangles, the EE draws just them */
                }
            }
            if (pass_budget == 0) {
                st->w_tris_over_budget += b->n_indices / 3;   /* nearest-first: everything left is the farthest geometry */
                continue;
            }
            unsigned before = pass_budget;
            if (cls == 2)
                gsKit_set_primalpha(gs, (r->materials[b->material].flags & RMS_MF_ADD) ? ALPHA_ADD : ALPHA_NORMAL, 0);
            if (!partial) { g_fade_a = 1.0f; g_fade_b = 0.0f; }
            draw_batch(gs, &v, r, b, st, &pass_budget, cls == 2 ? decal_zbias(&r->materials[b->material]) : 0, partial, NULL, 0);
            g_fade_a = 1.0f; g_fade_b = 0.0f;
            if (cls == 1) st->w_tris_atest += before - pass_budget;
            if (cls == 2) st->w_tris_decal += before - pass_budget;
        }
        left -= cap - pass_budget;
        props_pass(gs, &v, r, st, cls, &prop_ee);
        {
            const uint32_t t0 = ee_cycles();
            chain_send(gs);   /* EE-drawn batches first, then the VU1 chain of this pass */
            g_cyc_vu += ee_cycles() - t0;
        }
        if (cls == 1)
            gsKit_set_test(gs, GS_ATEST_OFF);
        if (cls == 2) {
            *gs->Test = saved_test;
            gsKit_set_test(gs, 0);
            gs->PrimAlphaEnable = saved_alpha;
            gsKit_set_primalpha(gs, ALPHA_NORMAL, 0);
        }
    }
    g_nwatch = 0;   /* given again for each frame */
    st->w_cyc_xform = g_cyc_xform;
    st->w_cyc_tri = g_cyc_tri;
    st->w_cyc_list = g_cyc_list;
    st->w_cyc_vu = g_cyc_vu;
    st->w_vu_tris = vu1w_stat_tris();
    st->w_vu_batches = vu1w_stat_batches();
    st->w_vu_chunks = vu1w_stat_chunks();
    perf_add(PERF_CULL, st->w_cyc_cull - prop_cull_cyc);
    perf_add(PERF_CHAIN, g_cyc_add);
    perf_add(PERF_CLIP, g_cyc_xform + g_cyc_tri);
    perf_add(PERF_CLIP_X, g_cyc_xform);
    perf_add(PERF_CLIP_T, g_cyc_tri);
    perf_add(PERF_PROPS, g_prop_cyc);
}

unsigned scene_solid_limit(void) { return g_solid_max; }
unsigned scene_solid_tri_limit(void) { return g_solid_tris_max; }

void scene_set_bilinear(int on) { g_bilinear = on; }

void scene_set_strips(int on) { vu1w_set_strips(on); }
void scene_set_pipe(int on) { vu1w_set_pipe(on); }
void scene_set_clip_vu0(int on) { g_clip_vu0 = on; }

void scene_set_fixes(int setup, int overlap, int clip, int vu1, int lists, int sort)
{
    g_fix_sort = sort;
    vu1w_set_uncached(lists);
    g_fix_setup = setup; g_fix_overlap = overlap; g_fix_clip = clip; g_fix_vu1 = vu1;
    vu1w_set_skip_same(setup);
    vu1w_set_fast(vu1);
}

void scene_frame_time(float work_ms)
{
    /* down faster than up, and slowly enough that what leaves can still fade (24 a frame over the 7 frames of a fade) */
    if (work_ms > FRAME_SLOW_MS) g_solid_max = g_solid_max > SOLID_BATCH_MIN + 24u ? g_solid_max - 24u : SOLID_BATCH_MIN;
    else if (work_ms < FRAME_CALM_MS) g_solid_max = g_solid_max + 8u < SOLID_BATCH_MAX ? g_solid_max + 8u : SOLID_BATCH_MAX;
    if (!g_tri_cap_on) {
        g_solid_tris_max = SOLID_TRIS_MAX;
    } else if (work_ms > g_slow_ms) {
        /* Set from what was really queued, not from the old limit: the first slow frame already lands near the right size. */
        float cut = SOLID_SCALE_K * (work_ms - g_target_ms) / work_ms;
        cut = cut > g_cut_max ? g_cut_max : cut;
        const unsigned base = g_last_solid_tris && g_last_solid_tris < g_solid_tris_max ? g_last_solid_tris : g_solid_tris_max;
        unsigned next = (unsigned)((float)base * (1.0f - cut));
        if (next < g_tris_min) next = g_tris_min;
        if (next < g_solid_tris_max) g_solid_tris_max = next;
    } else if (work_ms < g_calm_ms) {
        g_solid_tris_max = g_solid_tris_max + SOLID_TRIS_UP < SOLID_TRIS_MAX ? g_solid_tris_max + SOLID_TRIS_UP : SOLID_TRIS_MAX;
    }
    /* props and layers only give up more once the solid surfaces are down towards their floor and the frame is still slow */
    if (work_ms > g_slow_ms && (g_solid_max < SOLID_BATCH_MIN + 300u || (g_tri_cap_on && g_solid_tris_max < 2u * g_tris_min))) g_pressure = g_pressure + 0.02f < 1.0f ? g_pressure + 0.02f : 1.0f;
    else if (work_ms < FRAME_CALM_MS) g_pressure = g_pressure - 0.01f > 0.0f ? g_pressure - 0.01f : 0.0f;
}

/* react 0..10, cut 1..10, floor_idx 0..9 (the profile's perf_ values). 5, 5, 3 are the defaults above: react 5 = 29 ms, target 27,
 * climbs back under 25; cut 5 = half; floor 10 000. react 0 acts only on a frame that has already missed its 33 ms. */
void scene_set_tuning(int react, int cut, int floor_idx)
{
    static const unsigned floors[10] = { 4000, 6000, 8000, 10000, 14000, 18000, 24000, 32000, 44000, 60000 };
    react = react < 0 ? 0 : react > 10 ? 10 : react;
    cut = cut < 1 ? 1 : cut > 10 ? 10 : cut;
    floor_idx = floor_idx < 0 ? 0 : floor_idx > 9 ? 9 : floor_idx;
    g_slow_ms = 33.0f - 0.8f * (float)react;
    g_target_ms = g_slow_ms - 2.0f;
    g_calm_ms = g_slow_ms - 4.0f;
    g_cut_max = 0.1f * (float)cut;
    g_tris_min = floors[floor_idx];
}

void scene_set_tri_cap(int on) { g_tri_cap_on = on != 0; }

void scene_set_pressure(int held) { g_press_force = held; }   /* -1 follows the frame time, 0 or 1 holds it */
int scene_pressure_held(void) { return g_press_force; }
float scene_pressure(void) { return press_now(); }

void scene_draw(GSGLOBAL *gs, const Camera *c, SceneStats *st)
{
    if (g_rms) {
        st->draw_tris = st->drawn_quads = st->culled_quads = 0;
        st->vram_tex = g_vram_tex;
        world_draw(gs, c, st);
        return;
    }
    View v;
    view_setup(&v, c);
    st->draw_tris = st->drawn_quads = st->culled_quads = 0;
    st->vram_tex = g_vram_tex;

    for (unsigned qi = 0; qi < g_nquads; qi++) {
        const Quad *q = &g_quads[qi];

        /* Back-face cull: the face normal must point towards the eye. */
        V3 d = {v.pos.x - q->v[0].x, v.pos.y - q->v[0].y, v.pos.z - q->v[0].z};
        if (d.x * q->n.x + d.y * q->n.y + d.z * q->n.z <= 0.0f) {
            st->culled_quads++;
            continue;
        }

        CV cv[MAX_POLY], tmp[MAX_POLY];
        const float W = (float)g_tex[q->tex].Width, H = (float)g_tex[q->tex].Height;
        const float uvs[4][2] = { {0, 0}, {W, 0}, {W, H}, {0, H} };
        float zmin = 1e9f;
        for (int k = 0; k < 4; k++) {
            V3 p = {q->v[k].x - v.pos.x, q->v[k].y - v.pos.y, q->v[k].z - v.pos.z};
            cv[k].x = p.x * v.right.x + p.y * v.right.y + p.z * v.right.z;
            cv[k].y = p.x * v.up.x + p.y * v.up.y + p.z * v.up.z;
            cv[k].z = p.x * v.fwd.x + p.y * v.fwd.y + p.z * v.fwd.z;
            cv[k].u = uvs[k][0];
            cv[k].v = uvs[k][1];
            if (cv[k].z < zmin) zmin = cv[k].z;
        }

        /* Quad vertex order is (s0,t0)(s1,t0)(s1,t1)(s0,t1): map UV by the same corners. */
        int n = 4;
        CV *a = clip_polygon(cv, tmp, &n, 31u, v.gx, v.gy);
        if (n < 3) {
            st->culled_quads++;
            continue;
        }

        /* Cheap vertex-style lighting: a fixed sun direction on the face normal plus distance fog. */
        float lit = 0.55f + 0.30f * (q->n.y * 0.7f + q->n.x * 0.5f + q->n.z * 0.3f) + 0.15f * fabsf(q->n.y);
        float fog = 1.0f - fminf(1.0f, fmaxf(0.0f, (zmin - 10.0f) / 40.0f)) * 0.6f;
        int lum = (int)(0x80 * fminf(1.0f, fmaxf(0.15f, lit * fog)));
        draw_poly(gs, &g_tex[q->tex], a, n, &v, GS_SETREG_RGBAQ(lum, lum, lum, 0x80, 0), st);
        st->drawn_quads++;
    }
}

/* Other players from the server: a flat billboard per feet position (CoD4 units), depth-tested against the world. */
void scene_draw_markers(GSGLOBAL *gs, const Camera *c, const float (*feet)[3], unsigned n, float half_w, float height, unsigned rgb)
{
    View v;
    view_setup(&v, c);
    for (unsigned i = 0; i < n; i++) {
        const float bx = feet[i][0] * WORLD_SCALE, by = feet[i][2] * WORLD_SCALE, bz = feet[i][1] * WORLD_SCALE;
        const float hw = half_w * WORLD_SCALE, hh = height * WORLD_SCALE;
        const float dx = bx - v.pos.x, dy = by - v.pos.y, dz = bz - v.pos.z;
        const float d = dx * v.fwd.x + dy * v.fwd.y + dz * v.fwd.z;
        if (d < NEAR_Z * 2.0f || dx * dx + dz * dz < 4.0f * hw * hw) continue;   /* a marker the camera is inside or touching would paint the whole screen */
        const float cr = dx * v.right.x + dy * v.right.y + dz * v.right.z;
        const float cu = dx * v.up.x + dy * v.up.y + dz * v.up.z;
        const float inv = 1.0f / d;
        const float x0 = v.cx + (cr - hw) * inv * v.fx, x1 = v.cx + (cr + hw) * inv * v.fx;
        const float y0 = v.cy - (cu + hh) * inv * v.fy, y1 = v.cy - cu * inv * v.fy;
        if (x1 < 0.0f || x0 > SCREEN_W || y1 < 0.0f || y0 > SCREEN_H) continue;
        const int iz = depth_to_z(d);
        const uint64_t col = GS_SETREG_RGBAQ((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff, 0x80, 0);
        gsKit_prim_triangle_3d(gs, x0, y0, iz, x1, y0, iz, x0, y1, iz, col);
        gsKit_prim_triangle_3d(gs, x1, y0, iz, x1, y1, iz, x0, y1, iz, col);
    }
}

int scene_project_depth(const Camera *c, const float pos[3], float pull, float *sx, float *sy, int *z, float *px_per_unit, float *dist)
{
    View v;
    view_setup(&v, c);
    const float dx = pos[0] * WORLD_SCALE - v.pos.x, dy = pos[2] * WORLD_SCALE - v.pos.y, dz = pos[1] * WORLD_SCALE - v.pos.z;
    const float d = dx * v.fwd.x + dy * v.fwd.y + dz * v.fwd.z;
    *dist = sqrtf(dx * dx + dy * dy + dz * dz) / WORLD_SCALE;
    if (d < NEAR_Z * 2.0f) return 0;
    *sx = v.cx + (dx * v.right.x + dy * v.right.y + dz * v.right.z) / d * v.fx;
    *sy = v.cy - (dx * v.up.x + dy * v.up.y + dz * v.up.z) / d * v.fy;
    *px_per_unit = v.fx * WORLD_SCALE / d;
    float near_d = d - pull * WORLD_SCALE;
    if (near_d < NEAR_Z * 2.0f) near_d = NEAR_Z * 2.0f;
    *z = depth_to_z(near_d);
    return 1;
}

/* Projects a CoD4-unit position to screen pixels (SCREEN_W x SCREEN_H space). Returns 0 when it is behind the camera;
   the position is still returned (mirrored) so the caller can point at it from the screen edge. */
int scene_project(const Camera *c, const float pos[3], float *sx, float *sy)
{
    View v;
    view_setup(&v, c);
    const float dx = pos[0] * WORLD_SCALE - v.pos.x, dy = pos[2] * WORLD_SCALE - v.pos.y, dz = pos[1] * WORLD_SCALE - v.pos.z;
    const float d = dx * v.fwd.x + dy * v.fwd.y + dz * v.fwd.z;
    const float cr = dx * v.right.x + dy * v.right.y + dz * v.right.z;
    const float cu = dx * v.up.x + dy * v.up.y + dz * v.up.z;
    if (d < NEAR_Z * 2.0f) {
        *sx = cr >= 0.0f ? (float)SCREEN_W + 1.0f : -1.0f;
        *sy = (float)SCREEN_H * 0.5f;
        return 0;
    }
    *sx = v.cx + cr / d * v.fx;
    *sy = v.cy - cu / d * v.fy;
    return 1;
}
