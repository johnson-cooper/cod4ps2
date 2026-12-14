/* SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/viewmodel.h"
#include "renderer/fx.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <gsInline.h>
#include <kernel.h>

#include "core/common.h"
#include "filesystem/fs.h"
#include "filesystem/loader.h"
#include "platform/gfx.h"
#include "debug/perf.h"
#include "renderer/gs_stq.h"
#include "renderer/vu0_vertex.h"
#include "renderer/vu1.h"

#ifndef VM_VU0
#define VM_VU0 1   /* 0: the vertices on the FPU instead (to compare images; the VU rounds differently in the last bits) */
#endif

#define VM_SCOPE 0x100u          /* on the first material: aiming looks through a full-screen scope */
#define VM_FILE_MAX KIB(568)
#define VM_PATCH_MAX KIB(24)      /* a camouflage patch; the largest is 22 KB */
#define VM_MAX_GROUPS 16u      /* rigid parts of the sprint */
#define VM_MAX_VERTS 5600u
#define VM_MAX_MATS 10u
#define VM_VRAM KIB(192)
#define VM_NEAR 2.0f            /* inches from the eye */
#define VM_LIST_CAP (3u * 4200u) /* visible triangle corners kept from one frame to the next */
#define VM_PACKET_BYTES (VM_LIST_CAP * 24u + VM_MAX_MATS * 32u)   /* one ready packet: each material a GIF tag, its vertices and padding */

typedef struct { int16_t hip[3], ads[3]; float u, v; uint8_t light, pad[3]; } VmVert;
typedef struct { uint16_t tex_w, tex_h, first_tri, tri_count; uint32_t tex_off, blend; } VmMat;   /* blend: low byte 0 opaque, 1 alpha, 2 additive (listed last); VM_SCOPE */
typedef struct { float x, y, z, u, v, l; } VmPoint;   /* camera space: x right, y up, z forward */
typedef struct { float sx, sy; uint32_t out, pad; uint64_t rgbaq, st, xyz2, pad2; } __attribute__((aligned(16))) VmScreen;   /* a vertex projected once per rebuild */
enum { OUT_NEAR = 1, OUT_LEFT = 2, OUT_RIGHT = 4, OUT_ABOVE = 8, OUT_BELOW = 16, OUT_WILD = 32 };

static uint8_t *g_file;
static uint8_t g_patch[VM_PATCH_MAX + 64] __attribute__((aligned(64)));
static LoadJob g_job;                          /* the mesh, then its camouflage patch, read in the background */
static unsigned g_stage, g_read_weapon, g_read_camo;   /* 0 nothing being read, 1 the mesh, 2 the patch */
static long g_plain;                           /* the mesh's length, while its patch is read */
static int g_wanted;                           /* the asked-for weapon is not in g_file yet */
static float (*g_cam)[4];                       /* each vertex in camera space, for the near-plane clip */
static VmScreen *g_scr;
/* The ready packets, written through the uncached alias and sent from where they are by a DMA REF tag in the gsKit queue: a weapon at
 * rest costs a few registers a frame. Two, used in turn: the queue of the last frame may still be reading the one built then. */
static uint8_t *g_packet[2];
static unsigned g_cur;                          /* the packet last built */
static uint32_t g_vram;
static GSTEXTURE g_tex[VM_MAX_MATS];
static unsigned g_weapon, g_camo, g_nv, g_nt, g_nm;
static unsigned g_at[VM_MAX_MATS], g_qwc[VM_MAX_MATS];   /* each material's part of the packet, in quadwords */
static unsigned g_corners;
static float g_key[7];                         /* fov, aim, kick, lower, reload, sprint, swing the cached list was built for */
static const int16_t *g_sprint;                /* sprint motions: samples x groups x 12, or NULL */
static unsigned g_groups, g_sn[3], g_sms[3];   /* its parts; samples and milliseconds of in, loop and out */
static int g_sstate;                           /* 0 not sprinting, 1 in or looping, 2 coming out */
static uint32_t g_ssince;
static const int16_t *g_frames;                /* reload samples: g_nf x g_nv x 3 */
static unsigned g_nf, g_reload_ms[2];
static int g_cached;
static int16_t g_muzzle[6];                    /* muzzle point at the hip, then aiming */
static const VmVert *g_v;
static const uint16_t *g_idx;
static const VmMat *g_m;

int viewmodel_init(GSGLOBAL *gs, Arena *perm)
{
    g_file = (uint8_t *)arena_alloc(perm, VM_FILE_MAX + 64, 64);
    g_cam = (float (*)[4])arena_alloc(perm, sizeof *g_cam * VM_MAX_VERTS, 16);
    for (int i = 0; i < 2; i++) {
        g_packet[i] = (uint8_t *)arena_alloc(perm, VM_PACKET_BYTES, 64);
        if (g_packet[i]) {   /* nothing of it may stay in the data cache: from here on it is only used through the uncached alias */
            SyncDCache(g_packet[i], g_packet[i] + VM_PACKET_BYTES - 1);
            g_packet[i] = (uint8_t *)((uint32_t)g_packet[i] | 0x30000000u);
        }
    }
    g_vram = gsKit_vram_alloc(gs, VM_VRAM, GSKIT_ALLOC_USERBUFFER);
    g_scr = (VmScreen *)arena_alloc(perm, sizeof(VmScreen) * VM_MAX_VERTS, 16);
    return g_file && g_cam && g_scr && g_packet[0] && g_packet[1] && g_vram != GSKIT_ALLOC_ERROR;
}

/* Checks every count, offset and index of the file before anything is drawn from it. */
static int parse(long size)
{
    const uint8_t *f = g_file;
    if (size < 40 || memcmp(f, "VMD4", 4) != 0) return 0;
    uint16_t h[4];
    uint32_t total;
    memcpy(h, f + 4, sizeof h);
    memcpy(&total, f + 12, sizeof total);
    uint16_t ms[2];
    uint32_t frames_off;
    memcpy(ms, f + 16, sizeof ms);
    memcpy(&frames_off, f + 20, sizeof frames_off);
    const unsigned nv = h[0], nt = h[1], nm = h[2];
    if (total != (uint32_t)size || nv == 0 || nv > VM_MAX_VERTS || nm == 0 || nm > VM_MAX_MATS) return 0;
    const size_t head = 40u + 16u * nm, verts = sizeof(VmVert) * nv, idx = 6u * (size_t)nt;
    if (head + verts + idx > (size_t)size) return 0;
    const unsigned nf = h[3];
    if (nf > 32u || (frames_off & 1u) || (size_t)frames_off + (size_t)6u * nf * nv > (size_t)size) return 0;
    g_frames = (const int16_t *)(f + frames_off);
    g_nf = nf;
    g_reload_ms[0] = ms[0];
    g_reload_ms[1] = ms[1];
    uint32_t sprint_off;
    memcpy(&sprint_off, f + 36, sizeof sprint_off);
    g_sprint = NULL;
    if (sprint_off) {
        if ((sprint_off & 1u) || (size_t)sprint_off + 12u > (size_t)size) return 0;
        const uint8_t *s = f + sprint_off;
        uint16_t sms[3];
        memcpy(sms, s + 4, sizeof sms);
        g_groups = s[0];
        for (int i = 0; i < 3; i++) { g_sn[i] = s[1 + i]; g_sms[i] = sms[i]; }
        if (!g_groups || g_groups > VM_MAX_GROUPS || g_sn[0] < 2u || !g_sn[1] || g_sn[2] < 2u) return 0;
        if ((size_t)sprint_off + 12u + (size_t)24u * g_groups * (g_sn[0] + g_sn[1] + g_sn[2]) > (size_t)size) return 0;
        g_sprint = (const int16_t *)(s + 12);
    }
    g_m = (const VmMat *)(f + 40);
    memcpy(g_muzzle, f + 24, sizeof g_muzzle);
    g_v = (const VmVert *)(f + head);
    for (unsigned i = 0; g_sprint && i < nv; i++)
        if (g_v[i].pad[0] >= g_groups) return 0;
    g_idx = (const uint16_t *)(f + head + verts);
    for (unsigned i = 0; i < 3u * nt; i++)
        if (g_idx[i] >= nv) return 0;
    for (unsigned m = 0; m < nm; m++) {
        const VmMat *mt = &g_m[m];
        if ((unsigned)mt->first_tri + mt->tri_count > nt) return 0;
        if (!mt->tex_w) continue;
        if (mt->tex_w > 256 || mt->tex_h > 256 || (mt->tex_w & (mt->tex_w - 1)) || (mt->tex_h & (mt->tex_h - 1))) return 0;
        if ((mt->tex_off & 63u) || (size_t)mt->tex_off + 1024u + (size_t)mt->tex_w * mt->tex_h > (size_t)size) return 0;
    }
    g_nv = nv; g_nt = nt; g_nm = nm;
    return 1;
}

/* Puts a camouflage's runs over the plain file in g_file. Returns the new length, or 0 if the patch is not sound; a
 * bad one is found before anything is written. */
static long apply_camo(const uint8_t *p, long n)
{
    uint32_t total, runs;
    if (n < 12 || memcmp(p, "VMC1", 4) != 0) return 0;
    memcpy(&total, p + 4, 4);
    memcpy(&runs, p + 8, 4);
    if (total > VM_FILE_MAX) return 0;
    for (int write = 0; write < 2; write++) {
        long at = 12;
        for (uint32_t i = 0; i < runs; i++) {
            uint32_t off, len;
            if (at > n - 8) return 0;
            memcpy(&off, p + at, 4);
            memcpy(&len, p + at + 4, 4);
            at += 8;
            if (len > (uint32_t)(n - at) || off > total || len > total - off) return 0;
            if (write) memcpy(g_file + off, p + at, len);
            at += (long)((len + 3u) & ~3u);
        }
    }
    return (long)total;
}

static void upload(GSGLOBAL *gs)
{
    vu1_wait(PERF_WAIT_END);   /* the world may still be drawing */
    uint32_t at = g_vram;
    for (unsigned m = 0; m < g_nm; m++) {
        const VmMat *mt = &g_m[m];
        GSTEXTURE *t = &g_tex[m];
        memset(t, 0, sizeof *t);
        if (!mt->tex_w) continue;
        /* page-aligned (8 KiB) slices of the reserved block */
        const uint32_t sz = (gsKit_texture_size(mt->tex_w, mt->tex_h, GS_PSM_T8) + 8191u) & ~8191u;
        if (at + sz + 8192u > g_vram + VM_VRAM) continue;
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

/* The mesh is in g_file: check it and give its textures to video memory. */
static void arrived(GSGLOBAL *gs, long n)
{
    g_wanted = 0;
    if (!parse(n)) {
        printf("viewmodel: bad mesh for weapon %u\n", g_weapon);
        g_nt = 0;
        return;
    }
    upload(gs);
    printf("viewmodel: weapon %u camo %u, %u verts, %u tris\n", g_weapon, g_camo, g_nv, g_nt);
}

void viewmodel_select(GSGLOBAL *gs, unsigned weapon, unsigned camo)
{
    if (!g_file) return;
    if (weapon != g_weapon || camo != g_camo) {   /* nothing is drawn until the new one has arrived */
        g_weapon = weapon;
        g_camo = camo;
        g_nt = 0;
        g_cached = 0;
        g_sstate = 0;
        g_wanted = weapon != 0;
        g_job.cancel = 1;
        g_stage = 0;   /* whatever is being read is not used, even if this weapon is asked for again before it ends */
    }
    if (g_job.state == LOAD_BUSY) return;   /* its buffer is still being written */
    char path[48];
    const unsigned stage = g_stage;
    g_stage = 0;
    if (stage && g_wanted && g_read_weapon == g_weapon && g_read_camo == g_camo) {
        if (stage == 1u) {
            if (g_job.state != LOAD_DONE) {
                printf("viewmodel: no mesh for weapon %u\n", g_weapon);
                g_wanted = 0;
                return;
            }
            g_plain = g_job.size;
            if (g_camo >= 1u && g_camo <= 6u) {
                snprintf(path, sizeof path, "cod4ps2/vm/w%u_c%u.vmc", g_weapon, g_camo);
                g_stage = 2u;
                loader_read(&g_job, path, g_patch, VM_PATCH_MAX);
                return;
            }
            arrived(gs, g_plain);
        } else {
            const long with = g_job.state == LOAD_DONE ? apply_camo(g_patch, g_job.size) : 0;
            if (!with) printf("viewmodel: no camouflage %u for weapon %u\n", g_camo, g_weapon);
            arrived(gs, with ? with : g_plain);
        }
        return;
    }
    if (!g_wanted) return;
    snprintf(path, sizeof path, "cod4ps2/vm/w%u.vmd", g_weapon);
    g_read_weapon = g_weapon;
    g_read_camo = g_camo;
    g_stage = 1u;
    loader_read(&g_job, path, g_file, VM_FILE_MAX);
}

/* Empties the depth buffer (colour untouched) so the weapon is never cut off by a wall the player stands against:
 * a full-screen sprite whose alpha test always fails with "write depth only". */
static void clear_depth(GSGLOBAL *gs)
{
    const GSTEST saved = *gs->Test;
    gs->Test->ATE = 1;
    gs->Test->ATST = 0;    /* never */
    gs->Test->AFAIL = 2;   /* write the Z buffer only */
    gs->Test->ZTE = 1;
    gs->Test->ZTST = 1;    /* always */
    gsKit_set_test(gs, 0);
    for (int x = 0; x < SCREEN_W; x += 32)   /* in page-friendly strips: one screen-wide sprite crosses pages on every line */
        gsKit_prim_sprite(gs, (float)x, 0.0f, (float)(x + 32 < SCREEN_W ? x + 32 : SCREEN_W), (float)SCREEN_H, 0, GS_SETREG_RGBAQ(0, 0, 0, 0, 0));
    *gs->Test = saved;
    gsKit_set_test(gs, 0);
}

static VmPoint lerp_point(const VmPoint *a, const VmPoint *b, float t)
{
    VmPoint p = { a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t, VM_NEAR,
                  a->u + (b->u - a->u) * t, a->v + (b->v - a->v) * t, a->l + (b->l - a->l) * t };
    return p;
}

static inline uint32_t outcode(int x16, int y16)
{
    uint32_t out = 0;
    if (x16 < 0) out |= OUT_LEFT;
    if (x16 > SCREEN_W * 16) out |= OUT_RIGHT;
    if (y16 < 0) out |= OUT_ABOVE;
    if (y16 > SCREEN_H * 16) out |= OUT_BELOW;
    if (x16 > 1700 * 16 || x16 < -1700 * 16 || y16 > 1700 * 16 || y16 < -1700 * 16) out |= OUT_WILD;   /* the GS coordinates would wrap */
    return out;
}

/* camera-space point (z >= VM_NEAR) -> screen position, outcode and GS vertex */
static inline void project(GSGLOBAL *gs, const VmPoint *p, float fx, float fy, VmScreen *o)
{
    const float q = 1.0f / p->z;
    const float sx = SCREEN_W * 0.5f + p->x * q * fx, sy = SCREEN_H * 0.5f - p->y * q * fy;
    const uint8_t l = (uint8_t)p->l;
    uint32_t out = 0;
    if (sx < 0.0f) out |= OUT_LEFT;
    if (sx > (float)SCREEN_W) out |= OUT_RIGHT;
    if (sy < 0.0f) out |= OUT_ABOVE;
    if (sy > (float)SCREEN_H) out |= OUT_BELOW;
    if (fabsf(sx) > 1700.0f || fabsf(sy) > 1700.0f) out |= OUT_WILD;   /* the GS coordinates would wrap */
    o->sx = sx;
    o->sy = sy;
    o->out = out;
    if (out & OUT_WILD) return;
    const gs_rgbaq c = color_to_RGBAQ(l, l, l, 0x80, q);
    const gs_stq st = vertex_to_STQ(p->u * q, p->v * q);
    const gs_xyz2 xyz = vertex_to_XYZ2(gs, sx, sy, 64 + (int)(60000.0f * VM_NEAR * q));   /* larger is nearer */
    memcpy(&o->rgbaq, &c, 8);   /* the register data is the first doubleword of each */
    memcpy(&o->st, &st, 8);
    memcpy(&o->xyz2, &xyz, 8);
}

/* Appends the triangle unless it is off screen or faces away. Returns the new end of the packet. */
static inline GsU64 *emit(const VmScreen *a, const VmScreen *b, const VmScreen *c, GsU64 *d, const GsU64 *end)
{
    if ((a->out & b->out & c->out) || ((a->out | b->out | c->out) & OUT_WILD)) return d;
    /* back faces: the model's triangles run clockwise on screen when seen from the front */
    if ((b->sx - a->sx) * (c->sy - a->sy) - (b->sy - a->sy) * (c->sx - a->sx) <= 0.0f) return d;
    if (d == end) return d;
    d[0] = a->rgbaq; d[1] = a->st; d[2] = a->xyz2;
    d[3] = b->rgbaq; d[4] = b->st; d[5] = b->xyz2;
    d[6] = c->rgbaq; d[7] = c->st; d[8] = c->xyz2;
    return d + 9;
}

static int scoped(float aim)
{
    return g_nt && (g_m[0].blend & VM_SCOPE) && aim >= 0.9f;
}

/* The sniper scope: black around a round view, with a thin cross. Drawn instead of the weapon model. */
static void draw_scope(GSGLOBAL *gs)
{
    const u64 black = GS_SETREG_RGBAQ(0, 0, 0, 0x80, 0);
    const float cx = (float)SCREEN_W * 0.5f, cy = (float)SCREEN_H * 0.5f, ry = cy * 0.92f;
    const float rx = ry * ((float)SCREEN_W / (float)SCREEN_H) * 0.75f;   /* round on a 4:3 display */
    const int z = 65500;
    for (int y = 0; y < SCREEN_H; y += 2) {
        const float d = ((float)y + 1.0f - cy) / ry;
        const float half = d * d < 1.0f ? rx * sqrtf(1.0f - d * d) : 0.0f;
        gsKit_prim_sprite(gs, 0.0f, (float)y, cx - half, (float)(y + 2), z, black);
        gsKit_prim_sprite(gs, cx + half, (float)y, (float)SCREEN_W, (float)(y + 2), z, black);
    }
    gsKit_prim_sprite(gs, cx - rx, cy - 0.5f, cx + rx, cy + 0.5f, z, black);
    gsKit_prim_sprite(gs, cx - 0.5f, cy - ry, cx + 0.5f, cy + ry, z, black);
}

void viewmodel_flash(GSGLOBAL *gs, float fov, float aim, float kick, uint32_t seed)
{
    if (!g_nt || scoped(aim) || !(g_muzzle[0] | g_muzzle[1] | g_muzzle[2])) return;
    aim = aim < 0.0f ? 0.0f : (aim > 1.0f ? 1.0f : aim);
    float p[3];
    for (int i = 0; i < 3; i++) p[i] = ((float)g_muzzle[i] + (float)(g_muzzle[3 + i] - g_muzzle[i]) * aim) * (1.0f / 256.0f);
    const float z = p[0] - kick * (1.6f - 1.0f * aim);          /* the same recoil shift as the mesh */
    if (z < VM_NEAR) return;
    const float th = tanf(fov * 0.5f * 3.14159265f / 180.0f);
    const float fx = (SCREEN_W * 0.5f) / th, fy = (SCREEN_H * 0.5f) / (th * 0.75f);
    const float x = SCREEN_W * 0.5f - p[1] / z * fx, y = SCREEN_H * 0.5f - (p[2] + kick * (0.5f - 0.35f * aim)) / z * fy;
    /* Depth tested against the weapon just drawn, half an inch beyond the muzzle: the barrel, sights and hands hide the part of the
     * flash behind them. Smaller when aiming, so it does not crowd the sight picture. */
    fx_flash(gs, x, y, (3.5f - 2.0f * aim) / z * fx, 64 + (int)(60000.0f * VM_NEAR / (z + 0.5f)), seed);
}

int viewmodel_has_sprint(void)
{
    return g_nt && g_sprint;
}

unsigned viewmodel_reload_ms(int empty)
{
    return g_nt && g_nf > 1u ? g_reload_ms[empty ? 1 : 0] : 0u;
}

float viewmodel_sprint(int sprinting, uint32_t now_ms)
{
    if (!g_nt || !g_sprint) return -1.0f;
    if (sprinting && g_sstate != 1) { g_sstate = 1; g_ssince = now_ms; }
    else if (!sprinting && g_sstate == 1) { g_sstate = 2; g_ssince = now_ms; }
    if (!g_sstate) return -1.0f;
    uint32_t t = now_ms - g_ssince;
    if (g_sstate == 2) {
        if (t >= g_sms[2]) { g_sstate = 0; return -1.0f; }
        return (float)(g_sn[0] + g_sn[1]) + (float)t / (float)g_sms[2] * (float)(g_sn[2] - 1u);
    }
    if (t < g_sms[0]) return (float)t / (float)g_sms[0] * (float)(g_sn[0] - 1u);
    if (!g_sms[1]) return (float)g_sn[0];
    return (float)g_sn[0] + (float)((t - g_sms[0]) % g_sms[1]) / (float)g_sms[1] * (float)g_sn[1];
}

/* The motion of every part at a position among the sprint samples: rows of the rotation, then the shift in inches. */
static void sprint_motions(float at, float out[VM_MAX_GROUPS][12])
{
    unsigned i0 = (unsigned)at, i1 = i0 + 1u;
    const float t = at - (float)i0;
    const unsigned loop_end = g_sn[0] + g_sn[1], all = loop_end + g_sn[2];
    if (i0 >= g_sn[0] && i0 < loop_end && i1 == loop_end) i1 = g_sn[0];   /* round the loop */
    if (i0 >= all) i0 = all - 1u;
    if (i1 >= all) i1 = all - 1u;
    const int16_t *a = g_sprint + 12u * g_groups * i0, *b = g_sprint + 12u * g_groups * i1;
    for (unsigned g = 0; g < g_groups; g++, a += 12, b += 12)
        for (int k = 0; k < 12; k++)
            out[g][k] = ((float)a[k] + (float)(b[k] - a[k]) * t) * (k < 9 ? 1.0f / 16384.0f : 1.0f / 256.0f);
}

#if VM_VU0
/* The matrix vu0_vertex wants (three columns and the translation) for one rigid part, from its sprint motion (NULL: none) and the
 * frame's recoil, dip and knife swing: what the scalar loop below does one vertex at a time. */
static void vm_matrix(float out[16], const float *m, float rise_drop, float back, float s, float rc, float rs)
{
    static const float still[12] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f };
    if (!m) m = still;
    for (int j = 0; j < 4; j++) {
        const float k = j < 3 ? 1.0f / 256.0f : 1.0f;   /* the file's positions are 1/256 inch */
        const float wx = (j < 3 ? m[j] : m[9]) * k, wy = (j < 3 ? m[3 + j] : m[10]) * k, wz = (j < 3 ? m[6 + j] : m[11]) * k;
        float x = -wy, y = wz, z = wx;   /* the file's y points left */
        if (j == 3) { y += rise_drop; z -= back; }
        if (s > 0.0f) {   /* roll about a point below the eye */
            const float px = x, py = j == 3 ? y + 8.0f : y;
            x = rc * px - rs * py;
            y = rs * px + rc * py;
            if (j == 3) { x -= 5.0f * s; y -= 8.0f; z += 3.0f * s; }
        }
        out[4 * j] = x; out[4 * j + 1] = y; out[4 * j + 2] = z; out[4 * j + 3] = 0.0f;
    }
}
#endif

/* Transforms the mesh and writes the visible triangles of every material into the other ready packet. */
static void build_list(GSGLOBAL *gs, float fov, float aim, float kick, float lower, float reload, float sprint, float swing)
{
    /* a knife swing: the weapon is thrown across to the left and tipped over, then comes back (no animation of its own) */
    const float s = swing > 0.0f && swing < 1.0f ? sinf(swing * 3.14159265f) : 0.0f;
    const float roll = 0.9f * s, rc = cosf(roll), rs = sinf(roll);
    float motion[VM_MAX_GROUPS][12];
    const int running = g_sprint && sprint >= 0.0f && reload < 0.0f;
    if (running) sprint_motions(sprint, motion);
    const float th = tanf(fov * 0.5f * 3.14159265f / 180.0f);
    const float fx = (SCREEN_W * 0.5f) / th, fy = (SCREEN_H * 0.5f) / (th * 0.75f);
    /* recoil pushes the weapon back and up, less when aimed; lowering drops it out of the view */
    const float back = kick * (1.6f - 1.0f * aim), rise = kick * (0.5f - 0.35f * aim), drop = lower * 9.0f;
    const int16_t *f0 = NULL, *f1 = NULL;   /* the two reload samples around 'reload' */
    float ft = 0.0f;
    if (reload >= 0.0f && g_nf > 1u) {
        const float at = (reload > 1.0f ? 1.0f : reload) * (float)(g_nf - 1u);
        unsigned i0 = (unsigned)at;
        if (i0 > g_nf - 2u) i0 = g_nf - 2u;
        ft = at - (float)i0;
        f0 = g_frames + 3u * g_nv * i0;
        f1 = f0 + 3u * g_nv;
    }
#if VM_VU0
    static float kc[36] __attribute__((aligned(16)));
    static float part[VM_MAX_GROUPS][16] __attribute__((aligned(16)));
    static Vu0Out o_vu;
    kc[0] = SCREEN_W * 0.5f; kc[1] = SCREEN_H * 0.5f; kc[2] = 64.0f;          /* screen centre and depth offset */
    kc[4] = fx; kc[5] = -fy;                                                  /* focal lengths (y is down on the screen) */
    kc[10] = 60000.0f * VM_NEAR;                                              /* depth scale, times 1/z: larger is nearer */
    vm_matrix(&kc[12], NULL, rise - drop, back, s, rc, rs);
    kc[28] = f0 ? ft : running ? 0.0f : aim;                                  /* blend factor in x */
    vu0_load_consts(kc);
    if (running) for (unsigned g = 0; g < g_groups; g++) vm_matrix(part[g], motion[g], rise - drop, back, s, rc, rs);
    const float near_z = VM_NEAR;
    int32_t near_bits;
    memcpy(&near_bits, &near_z, sizeof near_bits);   /* positive floats order like their bits, negative ones come out below */
    unsigned loaded = VM_MAX_GROUPS;
    for (unsigned i = 0; i < g_nv; i++) {
        const VmVert *v = &g_v[i];
        const int16_t *a = v->hip, *b = v->hip;
        if (f0) { a = f0 + 3u * i; b = f1 + 3u * i; }
        else if (running) {
            if (v->pad[0] != loaded) { loaded = v->pad[0]; vu0_load_matrix(part[loaded]); }
        } else b = v->ads;
        uint32_t u, t;
        memcpy(&u, &v->u, sizeof u);
        memcpy(&t, &v->v, sizeof t);
        vu0_vertex_view((uint32_t)(int32_t)a[0] | ((uint64_t)(uint32_t)(int32_t)a[1] << 32), (uint32_t)(int32_t)a[2],
                        (uint32_t)(int32_t)b[0] | ((uint64_t)(uint32_t)(int32_t)b[1] << 32), (uint32_t)(int32_t)b[2],
                        u | ((uint64_t)t << 32), &o_vu, g_cam[i]);
        VmScreen *o = &g_scr[i];
        if (o_vu.i[7] < near_bits) { o->out = OUT_NEAR; continue; }
        const int xi = o_vu.i[4], yi = o_vu.i[5];   /* x and y times 16, cut toward zero */
        o->sx = o_vu.f[0]; o->sy = o_vu.f[1]; o->out = outcode(xi, yi);
        if (o->out & OUT_WILD) continue;
        int ix = xi + gs->OffsetX, iy = yi + gs->OffsetY;
        if (ix < 0) ix = 0;
        if (ix >= 4096 * 16) ix = 4096 * 16 - 1;
        if (iy < 0) iy = 0;
        if (iy >= 4096 * 16) iy = 4096 * 16 - 1;
        o->rgbaq = (uint64_t)(v->light * 0x010101u | 0x80000000u) | ((uint64_t)o_vu.i[10] << 32);   /* colour, and q */
        o->st = o_vu.q[4];
        o->xyz2 = (uint64_t)(uint32_t)ix | ((uint64_t)(uint32_t)iy << 16) | ((uint64_t)(uint32_t)o_vu.i[6] << 32);
    }
#else
    const float k = 1.0f / 256.0f;
    for (unsigned i = 0; i < g_nv; i++) {
        const VmVert *v = &g_v[i];
        float wx, wy, wz;
        if (f0) {
            const int16_t *a = f0 + 3u * i, *b = f1 + 3u * i;
            wx = ((float)a[0] + (float)(b[0] - a[0]) * ft) * k;
            wy = ((float)a[1] + (float)(b[1] - a[1]) * ft) * k;
            wz = ((float)a[2] + (float)(b[2] - a[2]) * ft) * k;
        } else if (running) {
            const float *m = motion[v->pad[0]];
            const float px = (float)v->hip[0] * k, py = (float)v->hip[1] * k, pz = (float)v->hip[2] * k;
            wx = m[0] * px + m[1] * py + m[2] * pz + m[9];
            wy = m[3] * px + m[4] * py + m[5] * pz + m[10];
            wz = m[6] * px + m[7] * py + m[8] * pz + m[11];
        } else {
            wx = ((float)v->hip[0] + (float)(v->ads[0] - v->hip[0]) * aim) * k;
            wy = ((float)v->hip[1] + (float)(v->ads[1] - v->hip[1]) * aim) * k;
            wz = ((float)v->hip[2] + (float)(v->ads[2] - v->hip[2]) * aim) * k;
        }
        VmPoint point, *p = &point;
        p->x = -wy;                    /* the file's y points left */
        p->y = wz + rise - drop;
        p->z = wx - back;
        if (s > 0.0f) {   /* roll about a point below the eye */
            const float px = p->x, py = p->y + 8.0f;
            p->x = rc * px - rs * py - 5.0f * s;
            p->y = rs * px + rc * py - 8.0f;
            p->z += 3.0f * s;
        }
        p->u = v->u; p->v = v->v;
        p->l = (float)v->light;
        if (p->z >= VM_NEAR) project(gs, p, fx, fy, &g_scr[i]);
        else g_scr[i].out = OUT_NEAR;
        g_cam[i][0] = p->x; g_cam[i][1] = p->y; g_cam[i][2] = p->z;
    }
#endif

    g_cur ^= 1u;
    uint8_t *const packet = g_packet[g_cur];
    unsigned at = 0, corners = 0;
    for (unsigned m = 0; m < g_nm; m++) {
        const uint16_t *id = g_idx + 3u * g_m[m].first_tri;
        GsU64 *const tag = (GsU64 *)(packet + 16u * at), *d = tag + 2;
        const GsU64 *const end = d + 3u * (VM_LIST_CAP - corners);
        for (unsigned t = 0; t < g_m[m].tri_count; t++, id += 3) {
            const VmScreen *a = &g_scr[id[0]], *b = &g_scr[id[1]], *c = &g_scr[id[2]];
            if (!((a->out | b->out | c->out) & OUT_NEAR)) {
                d = emit(a, b, c, d, end);
            } else {   /* crosses the near plane: clip it */
                VmPoint pt[3];
                for (int e = 0; e < 3; e++) {
                    const float *p = g_cam[id[e]];
                    const VmVert *v = &g_v[id[e]];
                    pt[e] = (VmPoint){ p[0], p[1], p[2], v->u, v->v, (float)v->light };
                }
                VmScreen s[4];
                int np = 0;
                for (int e = 0; e < 3; e++) {
                    const VmPoint *p0 = &pt[e], *p1 = &pt[(e + 1) % 3];
                    const int i0 = p0->z >= VM_NEAR, i1 = p1->z >= VM_NEAR;
                    if (i0) s[np++] = g_scr[id[e]];
                    if (i0 != i1) {
                        const VmPoint cut = lerp_point(p0, p1, (VM_NEAR - p0->z) / (p1->z - p0->z));
                        project(gs, &cut, fx, fy, &s[np++]);
                    }
                }
                for (int f = 1; f + 1 < np; f++) d = emit(&s[0], &s[f], &s[f + 1], d, end);
            }
        }
        const unsigned n = (unsigned)(d - (tag + 2)) / 9u;
        if (n) gs_stq_tag(tag, n);
        g_at[m] = at;
        g_qwc[m] = n ? 1u + GS_STQ_QWC(n) : 0u;
        at += g_qwc[m];
        corners += 3u * n;
    }
    g_corners = corners;
    __asm__ volatile("sync.l" ::: "memory");   /* out of the write buffer before the DMA reads it */
}

/* Puts "transfer these quadwords from where they are" into the gsKit queue, in order with what is queued around it. */
static void queue_ref(GSGLOBAL *gs, const void *data, unsigned qwc)
{
    uint64_t *tag = (uint64_t *)gsKit_heap_alloc_dma(gs, 1, 16);
    tag[0] = DMATAG(qwc, DMA_ID_REF, data);
    tag[1] = 0;
}

unsigned viewmodel_draw(GSGLOBAL *gs, float fov, float aim, float kick, float lower, float reload, float sprint, float swing)
{
    if (!g_nt) return 0;
    aim = aim < 0.0f ? 0.0f : (aim > 1.0f ? 1.0f : aim);
    if (scoped(aim) && reload < 0.0f && swing < 0.0f) {
        draw_scope(gs);
        return 0;
    }
    /* a weapon at rest looks the same as last frame: reuse its vertices instead of transforming them again */
    if (!g_cached || g_key[0] != fov || g_key[1] != aim || g_key[2] != kick || g_key[3] != lower || g_key[4] != reload || g_key[5] != sprint || g_key[6] != swing) {
        build_list(gs, fov, aim, kick, lower, reload, sprint, swing);
        g_key[0] = fov; g_key[1] = aim; g_key[2] = kick; g_key[3] = lower; g_key[4] = reload; g_key[5] = sprint; g_key[6] = swing;
        g_cached = 1;
    }
    clear_depth(gs);
    gsKit_set_clamp(gs, GS_CMODE_REPEAT);
    const GSTEST saved_test = *gs->Test;
    const int saved_alpha = gs->PrimAlphaEnable;
    unsigned blending = 0;
    for (unsigned m = 0; m < g_nm; m++) {
        const GSTEXTURE *tex = &g_tex[m];
        const uint32_t blend = g_m[m].blend & 0xffu;
        if (blend) {   /* lens glass and reticles: blended, and leaving depth alone so one never hides another */
            if (!blending) {
                gs->Test->ATE = 1;
                gs->Test->ATST = 0;    /* never */
                gs->Test->AFAIL = 1;   /* write the frame buffer only */
                gsKit_set_test(gs, 0);
                gs->PrimAlphaEnable = GS_SETTING_ON;
                blending = 1;
            }
            gsKit_set_primalpha(gs, blend == 2u ? GS_SETREG_ALPHA(0, 2, 0, 1, 0) : GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
        }
        if (tex->Vram && g_qwc[m]) {
            gs_stq_head(gs, tex);
            queue_ref(gs, g_packet[g_cur] + 16u * g_at[m], g_qwc[m]);
        }
    }
    if (blending) {
        *gs->Test = saved_test;
        gsKit_set_test(gs, 0);
        gs->PrimAlphaEnable = saved_alpha;
        gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    }
    gsKit_set_clamp(gs, GS_CMODE_CLAMP);   /* also: the queue never ends on a REF tag, which gsKit would take for empty */
    return g_corners / 3u;
}
