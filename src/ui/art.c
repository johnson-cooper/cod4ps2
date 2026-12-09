/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/art.h"

#include <kernel.h>
#include <stdio.h>
#include <string.h>

#include <dmaKit.h>
#include <gsInline.h>

#include "debug/overlay.h"
#include "ui/progress.h"
#include "debug/perf.h"
#include "renderer/vu1.h"

#define Z 0xFFFF
#define HEAD 44u
#define SPRITE_BYTES 36u
#define PREVIEW_BYTES 28u
#define PREVIEW_W 128
#define PREVIEW_H 64
#define PREVIEW_SIZE (64u + PREVIEW_W * PREVIEW_H / 2u)   /* its palette and pixels */
#define SLOTS 6               /* weapon pictures kept in video memory at once */
#define GLYPHS 95u
#define CLUTS 128u
#define CLUT_VRAM 256u        /* one palette to a block */

/* The resident part of the file without the atlas: the palettes (before it), then the tables (moved down over it).
 * The permanent arena has no room for the atlas beside a large level, and it is only needed while being uploaded. */
static const uint8_t *g_file;
static char g_path[160];
static unsigned g_sprites, g_previews, g_width, g_height;
static uint32_t g_atlas, g_sprite_at, g_font_at, g_preview_at;

static int g_uploaded;
static u32 g_vram_atlas, g_vram_clut, g_vram_slots;
static uint32_t g_clut_of[CLUTS];  /* file offset of each palette now in video memory */
static unsigned g_cluts;
static struct { int preview; uint32_t used; } g_slot[SLOTS];
static uint32_t g_clock;
static uint8_t g_read[PREVIEW_SIZE] __attribute__((aligned(64)));

static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t get16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

int art_load(const char *path, Arena *arena)
{
    g_file = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) { printf("art: no %s: plain HUD and menus\n", path); return 0; }
    uint8_t head[HEAD];
    uint8_t *data = NULL;
    uint32_t resident = 0, tables = 0, tables_len = 0, atlas = 0;
    if (fread(head, 1, HEAD, f) == HEAD && memcmp(head, "HUD1", 4) == 0) {
        g_sprites = get16(head + 4); g_previews = get16(head + 6); g_width = get16(head + 8); g_height = get16(head + 10);
        g_atlas = get32(head + 12); g_sprite_at = get32(head + 16); g_font_at = get32(head + 20); g_preview_at = get32(head + 24);
        tables = get32(head + 28); tables_len = get32(head + 32); resident = get32(head + 36);
        if (resident > HEAD && resident <= 256u * 1024u && g_width == 512u && g_height <= 512u && (g_atlas & 63u) == 0
            && g_atlas >= HEAD && g_atlas + g_width * g_height / 2u <= resident) {
            atlas = g_width * g_height / 2u;
            const uint32_t end = g_atlas + atlas;   /* everything but the palettes lies behind the atlas */
            if (g_sprite_at >= end && g_sprite_at + SPRITE_BYTES * g_sprites <= resident && g_font_at >= end
                && g_font_at + 4u + 2u * (4u + 10u * GLYPHS) <= resident && g_preview_at >= end
                && g_preview_at + PREVIEW_BYTES * g_previews <= resident && tables >= end && tables <= resident && tables_len <= resident - tables)
                data = (uint8_t *)arena_alloc(arena, resident - atlas, 64);
        }
    }
    if (data) {
        memcpy(data, head, HEAD);
        if (fread(data + HEAD, 1, g_atlas - HEAD, f) != g_atlas - HEAD || fseek(f, (long)(g_atlas + atlas), SEEK_SET) != 0
            || fread(data + g_atlas, 1, resident - g_atlas - atlas, f) != resident - g_atlas - atlas) data = NULL;
    }
    fclose(f);
    if (!data) { printf("art: %s is not usable\n", path); return 0; }
    g_file = data;
    g_sprite_at -= atlas; g_font_at -= atlas; g_preview_at -= atlas; tables -= atlas;
    snprintf(g_path, sizeof g_path, "%s", path);
    prog_load((char *)data + tables, tables_len);
    g_uploaded = 0;
    printf("art: %u sprites, %u pictures, %u KiB resident, %u ranks\n", g_sprites, g_previews, (unsigned)((resident - atlas) / 1024u), prog_ranks());
    return 1;
}

int art_ok(void) { return g_file != NULL; }
void art_reset(void) { g_uploaded = 0; }

static void send(const void *mem, int width, int height, u32 vram, u32 psm, u32 tbw, u8 clut)
{
    SyncDCache((void *)mem, (uint8_t *)mem + (psm == GS_PSM_T4 ? width * height / 2 : width * height * 4));
    vu1_wait(PERF_WAIT_END);   /* the world may still be drawing */
    gsKit_texture_send((u32 *)mem, width, height, vram, psm, tbw, clut);
}

/* The video memory address of a palette of the file, uploading it the first time. */
static u32 clut_vram(uint32_t at)
{
    unsigned i = 0;
    while (i < g_cluts && g_clut_of[i] != at) i++;
    if (i == g_cluts) {
        if (g_cluts == CLUTS || (at & 63u) || at + 64u > g_atlas) return g_vram_clut;
        g_clut_of[g_cluts++] = at;
        send(g_file + at, 8, 2, g_vram_clut + CLUT_VRAM * i, GS_PSM_CT32, 1, GS_CLUT_PALLETE);
    }
    return g_vram_clut + CLUT_VRAM * i;
}

/* The atlas, from the file to video memory by way of the frame scratch arena. */
static int send_atlas(void)
{
    Arena *scratch = mem_arena(ARENA_FRAME0);
    const size_t mark = arena_mark(scratch);
    const uint32_t bytes = g_width * g_height / 2u;
    uint8_t *pixels = (uint8_t *)arena_alloc(scratch, bytes, 64);
    FILE *f = pixels ? fopen(g_path, "rb") : NULL;
    const int ok = f && fseek(f, (long)g_atlas, SEEK_SET) == 0 && fread(pixels, 1, bytes, f) == bytes;
    if (f) fclose(f);
    if (ok) {
        send(pixels, (int)g_width, (int)g_height, g_vram_atlas, GS_PSM_T4, g_width / 64u, GS_CLUT_TEXTURE);
        dmaKit_wait(DMA_CHANNEL_GIF, 0);   /* the memory is handed back below */
    }
    arena_reset_to(scratch, mark);
    return ok;
}

static int ready(GSGLOBAL *gs)
{
    if (!g_file) return 0;
    if (g_uploaded) return 1;
    g_vram_atlas = gsKit_vram_alloc(gs, gsKit_texture_size(g_width, g_height, GS_PSM_T4), GSKIT_ALLOC_USERBUFFER);
    g_vram_clut = gsKit_vram_alloc(gs, CLUT_VRAM * CLUTS, GSKIT_ALLOC_USERBUFFER);
    g_vram_slots = gsKit_vram_alloc(gs, SLOTS * gsKit_texture_size(PREVIEW_W, PREVIEW_H, GS_PSM_T4), GSKIT_ALLOC_USERBUFFER);
    if (g_vram_atlas == GSKIT_ALLOC_ERROR || g_vram_clut == GSKIT_ALLOC_ERROR || g_vram_slots == GSKIT_ALLOC_ERROR) {
        printf("art: no video memory left: plain HUD and menus\n");
        g_file = NULL;
        return 0;
    }
    if (!send_atlas()) {
        printf("art: the atlas could not be read: plain HUD and menus\n");
        g_file = NULL;
        return 0;
    }
    g_cluts = 0;
    for (int i = 0; i < SLOTS; i++) { g_slot[i].preview = -1; g_slot[i].used = 0; }
    g_uploaded = 1;
    return 1;
}

static void blend_on(GSGLOBAL *gs)
{
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    gs->PrimAlphaEnable = GS_SETTING_ON;
}

static GSTEXTURE texture(u32 vram, u32 clut, int w, int h, int smooth)
{
    GSTEXTURE t;
    memset(&t, 0, sizeof t);
    t.Width = w; t.Height = h;
    t.PSM = GS_PSM_T4;
    t.ClutPSM = GS_PSM_CT32;
    t.ClutStorageMode = GS_CLUT_STORAGE_CSM1;
    t.TBW = w < 128 ? 2 : w / 64;
    t.Vram = vram;
    t.VramClut = clut;
    t.Filter = smooth ? GS_FILTER_LINEAR : GS_FILTER_NEAREST;
    return t;
}

static const uint8_t *find(const char *name)
{
    if (!g_file) return NULL;
    for (unsigned i = 0; i < g_sprites; i++) {
        const uint8_t *s = g_file + g_sprite_at + SPRITE_BYTES * i;
        if (strncmp((const char *)s, name, 23) == 0) return s;
    }
    return NULL;
}

int art_has(const char *name) { return find(name) != NULL; }

int art_sprite(GSGLOBAL *gs, const char *name, float x, float y, float w, float h, u64 rgba)
{
    const uint8_t *s = find(name);
    if (!s || !ready(gs)) return 0;
    const float u = (float)get16(s + 24), v = (float)get16(s + 26), uw = (float)get16(s + 28), vh = (float)get16(s + 30);
    GSTEXTURE t = texture(g_vram_atlas, clut_vram(get32(s + 32)), (int)g_width, (int)g_height, 1);
    blend_on(gs);
    gsKit_prim_sprite_texture(gs, &t, x, y, u, v, x + w, y + h, u + uw, v + vh, Z, rgba);
    return 1;
}

int art_preview(GSGLOBAL *gs, const char *name, float x, float y, float w, float h)
{
    if (!ready(gs) || !name[0]) return 0;
    int p = -1;
    for (unsigned i = 0; i < g_previews && p < 0; i++)
        if (strncmp((const char *)g_file + g_preview_at + PREVIEW_BYTES * i, name, 23) == 0) p = (int)i;
    if (p < 0) return 0;
    int slot = 0;
    for (int i = 0; i < SLOTS; i++) {
        if (g_slot[i].preview == p) { slot = i; break; }
        if (g_slot[i].used < g_slot[slot].used) slot = i;
    }
    const u32 step = gsKit_texture_size(PREVIEW_W, PREVIEW_H, GS_PSM_T4);
    const u32 vram = g_vram_slots + step * (u32)slot;
    const u32 clut = g_vram_clut + CLUT_VRAM * (CLUTS - 1u - (unsigned)slot);   /* the last blocks: the pictures' own */
    if (g_slot[slot].preview != p) {
        const uint32_t at = get32(g_file + g_preview_at + PREVIEW_BYTES * (unsigned)p + 24);
        FILE *f = fopen(g_path, "rb");
        const int ok = f && fseek(f, (long)at, SEEK_SET) == 0 && fread(g_read, 1, PREVIEW_SIZE, f) == PREVIEW_SIZE;
        if (f) fclose(f);
        if (!ok) return 0;
        send(g_read, 8, 2, clut, GS_PSM_CT32, 1, GS_CLUT_PALLETE);
        send(g_read + 64, PREVIEW_W, PREVIEW_H, vram, GS_PSM_T4, 2, GS_CLUT_TEXTURE);
        g_slot[slot].preview = p;
    }
    g_slot[slot].used = ++g_clock;
    GSTEXTURE t = texture(vram, clut, PREVIEW_W, PREVIEW_H, 1);
    blend_on(gs);
    gsKit_prim_sprite_texture(gs, &t, x, y, 0.0f, 0.0f, x + w, y + h, (float)PREVIEW_W, (float)PREVIEW_H, Z, GS_SETREG_RGBAQ(0x80, 0x80, 0x80, 0x80, 0));
    return 1;
}

/* A font's glyph records, and its line height. */
static const uint8_t *font(int f, unsigned *height)
{
    const uint8_t *at = g_file + g_font_at + 4u + (f ? 4u + 10u * GLYPHS : 0u);
    *height = get16(at);
    return at + 4u;
}

int art_text_width(int f, const char *s)
{
    if (!g_file) return (f ? 12 : 6) * (int)strlen(s);   /* the built-in font, doubled for the big one */
    unsigned height;
    const uint8_t *g = font(f, &height);
    int w = 0;
    for (; *s; s++) {
        const unsigned c = (unsigned char)*s - 32u;
        w += g[10u * (c < GLYPHS ? c : '?' - 32u) + 8u];
    }
    return w;
}

int art_text(GSGLOBAL *gs, int f, int x, int y, u64 rgba, const char *s)
{
    if (!ready(gs)) {
        blend_on(gs);
        overlay_text(gs, x, y + (f ? 5 : 4), f ? 2 : 1, rgba, s);
        return art_text_width(f, s);
    }
    unsigned height;
    const uint8_t *glyphs = font(f, &height);
    GSTEXTURE t = texture(g_vram_atlas, clut_vram(get32(g_file + g_font_at)), (int)g_width, (int)g_height, 0);
    blend_on(gs);
    const int base = y + (int)height;
    int cx = x;
    for (; *s; s++) {
        const unsigned c = (unsigned char)*s - 32u;
        const uint8_t *g = glyphs + 10u * (c < GLYPHS ? c : '?' - 32u);
        const unsigned w = g[4], h = g[5];
        if (w && h) {
            const float px = (float)(cx + (int8_t)g[6]), py = (float)(base + (int8_t)g[7]);
            const float u = (float)get16(g), v = (float)get16(g + 2);
            gsKit_prim_sprite_texture(gs, &t, px, py, u, v, px + (float)w, py + (float)h, u + (float)w, v + (float)h, Z, rgba);
        }
        cx += g[8];
    }
    return cx - x;
}

int art_shadow_text(GSGLOBAL *gs, int f, int x, int y, u64 rgba, const char *s)
{
    art_text(gs, f, x + 1, y + 1, GS_SETREG_RGBAQ(0, 0, 0, 0x68, 0), s);
    return art_text(gs, f, x, y, rgba, s);
}

void art_rect(GSGLOBAL *gs, float x0, float y0, float x1, float y1, u64 rgba)
{
    blend_on(gs);
    gsKit_prim_sprite(gs, x0, y0, x1, y1, Z, rgba);
}
