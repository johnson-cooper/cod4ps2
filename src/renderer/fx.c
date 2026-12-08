/* SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/fx.h"

#include <math.h>

#include <gsInline.h>

#include "core/common.h"
#include "platform/gfx.h"

void fx_flash(GSGLOBAL *gs, float x, float y, float radius, int z, uint32_t seed)
{
    if (x < -radius || x > (float)SCREEN_W + radius || y < -radius || y > (float)SCREEN_H + radius) return;
    const int saved = gs->PrimAlphaEnable;
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 2, 0, 1, 0), 0);   /* Cs * As + Cd: adds light */
    const u64 core = GS_SETREG_RGBAQ(0xff, 0xe8, 0xa0, 0x80, 0), rim = GS_SETREG_RGBAQ(0xff, 0x80, 0x20, 0x00, 0);
    const float turn = (float)(seed % 17u) * 0.37f;
    float px = 0.0f, py = 0.0f;
    for (int i = 0; i <= 10; i++) {   /* five long and five short rays */
        const float a = turn + (float)i * 0.6283185f;
        const float r = (i % 10) & 1 ? radius * 0.35f : radius;
        const float nx = x + cosf(a) * r, ny = y + sinf(a) * r;
        if (i) gsKit_prim_triangle_gouraud_3d(gs, x, y, z, px, py, z, nx, ny, z, core, rim, rim);
        px = nx;
        py = ny;
    }
    gs->PrimAlphaEnable = saved;
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

#define FX_MAX 24

static struct { uint8_t kind; uint32_t key, born; float pos[3]; } g_fx[FX_MAX];

static uint32_t life_ms(unsigned kind)
{
    return kind == FX_SMOKE ? 17000u : kind == FX_FLASHBANG ? 1200u : 1800u;   /* longer than the server repeats an event, so it is not started twice */
}

void fx_clear(void)
{
    for (int i = 0; i < FX_MAX; i++) g_fx[i].kind = 0;
}

int fx_add(unsigned kind, uint32_t key, const float pos[3], uint32_t now, uint32_t age)
{
    if (!kind || age >= life_ms(kind)) return 0;
    int slot = -1, oldest = 0;
    for (int i = 0; i < FX_MAX; i++) {
        if (g_fx[i].kind && now - g_fx[i].born >= life_ms(g_fx[i].kind)) g_fx[i].kind = 0;
        if (g_fx[i].kind && g_fx[i].key == key) return 0;
        if (!g_fx[i].kind && slot < 0) slot = i;
        if (now - g_fx[i].born > now - g_fx[oldest].born) oldest = i;
    }
    if (slot < 0) slot = oldest;
    g_fx[slot].kind = (uint8_t)kind;
    g_fx[slot].key = key;
    g_fx[slot].born = now - age;
    for (int k = 0; k < 3; k++) g_fx[slot].pos[k] = pos[k];
    return age < 400u;
}

/* A round puff: opaque `alpha` in the middle, nothing at the rim. */
static void disc(GSGLOBAL *gs, float x, float y, float r, int z, unsigned cr, unsigned cg, unsigned cb, unsigned alpha)
{
    static float cs[13], sn[13];
    if (cs[0] == 0.0f)
        for (int i = 0; i <= 12; i++) { cs[i] = cosf((float)i * 0.52359878f); sn[i] = sinf((float)i * 0.52359878f); }
    if (r > 420.0f) r = 420.0f;
    if (x < -r || x > (float)SCREEN_W + r || y < -r || y > (float)SCREEN_H + r) return;
    const u64 mid = GS_SETREG_RGBAQ(cr, cg, cb, alpha, 0), rim = GS_SETREG_RGBAQ(cr, cg, cb, 0, 0);
    for (int i = 0; i < 12; i++)
        gsKit_prim_triangle_gouraud_3d(gs, x, y, z, x + cs[i] * r, y + sn[i] * r, z, x + cs[i + 1] * r, y + sn[i + 1] * r, z, mid, rim, rim);
}

/* A puff at a world position: `radius` in CoD4 units. */
static void puff(GSGLOBAL *gs, const Camera *c, const float pos[3], float radius, unsigned r, unsigned g, unsigned b, unsigned alpha)
{
    float x, y, ppu, dist;
    int z;
    if (!alpha || !scene_project_depth(c, pos, radius * 0.7f, &x, &y, &z, &ppu, &dist)) return;
    disc(gs, x, y, radius * ppu, z, r, g, b, alpha);
}

static void additive(GSGLOBAL *gs, int on)
{
    gsKit_set_primalpha(gs, on ? GS_SETREG_ALPHA(0, 2, 0, 1, 0) : GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

static float unit(uint32_t seed)   /* 0..1, fixed per seed */
{
    seed = seed * 2654435761u ^ (seed >> 13);
    return (float)((seed >> 8) & 1023u) * (1.0f / 1023.0f);
}

static void draw_smoke(GSGLOBAL *gs, const Camera *c, const float at[3], uint32_t t)
{
    const float grow = t < 2000u ? (float)t / 2000.0f : 1.0f;
    const float fade = t > 14000u ? (float)(17000u - t) / 3000.0f : 1.0f;
    for (unsigned i = 0; i < 18; i++) {
        const float a = (float)i * 2.39996f, out = (0.15f + 0.85f * unit(i * 7u + 1u)) * 150.0f * grow;
        const float p[3] = { at[0] + cosf(a) * out, at[1] + sinf(a) * out, at[2] + 15.0f + unit(i * 11u + 3u) * 110.0f * grow + sinf((float)t * 0.0007f + a) * 6.0f };
        const unsigned shade = 128u + (unsigned)(unit(i * 5u + 2u) * 40.0f);
        puff(gs, c, p, (60.0f + unit(i * 13u + 5u) * 45.0f) * (0.35f + 0.65f * grow), shade, shade, shade, (unsigned)(112.0f * fade));
    }
    float x, y, ppu, dist;   /* standing inside it: grey all round */
    int z;
    const float mid[3] = { at[0], at[1], at[2] + 55.0f };
    scene_project_depth(c, mid, 0.0f, &x, &y, &z, &ppu, &dist);
    const float inside = (170.0f * grow - dist) / 90.0f;
    if (inside > 0.0f) fx_wash(gs, 140, 140, 140, (unsigned)((inside > 1.0f ? 1.0f : inside) * 118.0f * fade));
}

static void draw_blast(GSGLOBAL *gs, const Camera *c, const float at[3], uint32_t t, unsigned kind, uint32_t seed)
{
    const float up[3] = { at[0], at[1], at[2] + 20.0f };
    if (kind == FX_FLASHBANG) {
        if (t < 220u) { additive(gs, 1); puff(gs, c, up, 90.0f + (float)t * 0.6f, 255, 255, 255, (220u - t) * 128u / 220u); additive(gs, 0); }
        return;
    }
    const int small = kind == FX_CONCUSSION;
    if (t > 80u) {   /* dust and smoke that rise and thin out */
        const float k = (float)(t - 80u) / 1720.0f;
        for (unsigned i = 0; i < 6; i++) {
            const float a = (float)i * 1.0472f + unit(seed + i), out = (20.0f + 70.0f * k) * (small ? 0.5f : 1.0f);
            const float p[3] = { at[0] + cosf(a) * out, at[1] + sinf(a) * out, at[2] + 20.0f + k * 80.0f * (0.4f + unit(seed + i * 3u)) };
            const unsigned shade = small ? 150u : 70u;
            puff(gs, c, p, (35.0f + 55.0f * k) * (small ? 0.7f : 1.0f), shade, shade - 6u, shade - 12u, (unsigned)(96.0f * (1.0f - k)));
        }
    }
    if (t < 380u && !small) {
        const float k = (float)t / 380.0f;
        additive(gs, 1);
        puff(gs, c, up, 60.0f + 130.0f * k, 255, 130, 30, (unsigned)(128.0f * (1.0f - k)));
        puff(gs, c, up, 30.0f + 60.0f * k, 255, 230, 160, (unsigned)(128.0f * (1.0f - k)));
        additive(gs, 0);
    }
}

void fx_draw(GSGLOBAL *gs, const Camera *c, uint32_t now)
{
    int any = 0;
    for (int i = 0; i < FX_MAX; i++) {
        if (g_fx[i].kind && now - g_fx[i].born >= life_ms(g_fx[i].kind)) g_fx[i].kind = 0;
        any |= g_fx[i].kind != 0;
    }
    if (!any) return;
    const int saved_alpha = gs->PrimAlphaEnable;
    const GSTEST saved_test = *gs->Test;
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gs->Test->ATE = 1;      /* behind walls they are hidden, but they do not write depth: colour only */
    gs->Test->ATST = 0;
    gs->Test->AFAIL = 1;
    gsKit_set_test(gs, 0);
    additive(gs, 0);
    for (int i = 0; i < FX_MAX; i++) {
        if (g_fx[i].kind == FX_SMOKE) draw_smoke(gs, c, g_fx[i].pos, now - g_fx[i].born);
        else if (g_fx[i].kind) draw_blast(gs, c, g_fx[i].pos, now - g_fx[i].born, g_fx[i].kind, g_fx[i].key);
    }
    *gs->Test = saved_test;
    gsKit_set_test(gs, 0);
    gs->PrimAlphaEnable = saved_alpha;
}

void fx_slash(GSGLOBAL *gs, float t)
{
    if (t < 0.08f || t > 0.62f) return;
    const float k = (t - 0.08f) / 0.54f;
    const float head = k * 1.8f > 1.0f ? 1.0f : k * 1.8f, tail = k < 0.35f ? 0.0f : (k - 0.35f) / 0.65f;
    const unsigned alpha = (unsigned)(96.0f * (1.0f - k * k));
    const int saved = gs->PrimAlphaEnable;
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 2, 0, 1, 0), 0);   /* adds light */
    const u64 edge = GS_SETREG_RGBAQ(0xd0, 0xd8, 0xe0, alpha, 0), none = GS_SETREG_RGBAQ(0xd0, 0xd8, 0xe0, 0, 0);
    float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
    for (int i = 0; i <= 12; i++) {   /* a curve from upper right to lower left, thickest in the middle */
        const float u = tail + (head - tail) * (float)i / 12.0f, v = 1.0f - u;
        const float x = (float)SCREEN_W * (v * v * 0.86f + 2.0f * v * u * 0.58f + u * u * 0.18f);
        const float y = (float)SCREEN_H * (v * v * 0.28f + 2.0f * v * u * 0.40f + u * u * 0.76f);
        const float w = 26.0f * sinf((float)i / 12.0f * 3.14159265f);
        const float nx = x + w * 0.6f, ny = y + w;
        if (i) {
            gsKit_prim_triangle_gouraud_3d(gs, ax, ay, 0xFFFF, x, y, 0xFFFF, bx, by, 0xFFFF, edge, edge, none);
            gsKit_prim_triangle_gouraud_3d(gs, x, y, 0xFFFF, nx, ny, 0xFFFF, bx, by, 0xFFFF, edge, none, none);
        }
        ax = x; ay = y; bx = nx; by = ny;
    }
    gs->PrimAlphaEnable = saved;
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

void fx_wash(GSGLOBAL *gs, unsigned r, unsigned g, unsigned b, unsigned alpha)
{
    if (!alpha) return;
    const int saved = gs->PrimAlphaEnable;
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    gsKit_prim_sprite(gs, 0.0f, 0.0f, (float)SCREEN_W, (float)SCREEN_H, 0xFFFF, GS_SETREG_RGBAQ(r, g, b, alpha > 128u ? 128u : alpha, 0));
    gs->PrimAlphaEnable = saved;
}
