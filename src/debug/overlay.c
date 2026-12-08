/* SPDX-License-Identifier: GPL-3.0-only */
#include "debug/overlay.h"

#include <stdio.h>
#include <string.h>

#include "memory/arena.h"

/* Classic 5x7 column-major font, ASCII 32..95 (lowercase is drawn as uppercase). Bit 0 = top row. */
static const uint8_t k_font[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62}, {0x36,0x49,0x56,0x20,0x50}, {0x00,0x08,0x07,0x03,0x00},
    {0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00}, {0x2A,0x1C,0x7F,0x1C,0x2A}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x80,0x70,0x30,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x00,0x60,0x60,0x00}, {0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14}, {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
    {0x3E,0x41,0x5D,0x59,0x4E}, {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40}, {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63}, {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04}, {0x40,0x40,0x40,0x40,0x40},
};

#define OVERLAY_Z 0xFFFF

/* The text is drawn from a font texture, one textured sprite per character. (The first version drew every lit pixel run of every
 * glyph as its own sprite: ~18 000 sprites and 4.5 ms of EE time per frame for the full overlay, enough on its own to push a
 * 12 ms scene past a 60 Hz frame.) 16 x 6 cells of 8 x 8 texels, white glyphs on alpha 0, modulated by the vertex colour. */
#define FONT_W 128
#define FONT_H 64
static uint32_t g_font_px[FONT_W * FONT_H] __attribute__((aligned(64)));
static GSTEXTURE g_font;
static int g_font_ready;

static void font_init(GSGLOBAL *gs)
{
    for (int c = 0; c < 64; c++) {   /* the table holds ASCII 32..95 */
        const uint8_t *g = k_font[c];
        const int ox = (c % 16) * 8, oy = (c / 16) * 8;
        for (int col = 0; col < 5; col++)
            for (int row = 0; row < 7; row++)
                if (g[col] & (1u << row))
                    g_font_px[(oy + row) * FONT_W + ox + col] = 0x80FFFFFFu;   /* A8 B8 G8 R8: alpha 0x80 = opaque on the GS */
    }
    memset(&g_font, 0, sizeof g_font);
    g_font.Width = FONT_W; g_font.Height = FONT_H;
    g_font.PSM = GS_PSM_CT32;
    g_font.TBW = FONT_W / 64;
    g_font.Mem = (u32 *)g_font_px;
    g_font.Filter = GS_FILTER_NEAREST;
    g_font.Vram = gsKit_vram_alloc(gs, gsKit_texture_size(FONT_W, FONT_H, GS_PSM_CT32), GSKIT_ALLOC_USERBUFFER);
    if (g_font.Vram == GSKIT_ALLOC_ERROR) return;
    gsKit_texture_upload(gs, &g_font);
    g_font_ready = 1;
}

/* The font lives in VRAM after the world's textures; a world reload rewinds VRAM, so the font is uploaded again on next use. */
void overlay_font_reset(void) { g_font_ready = 0; }

void overlay_text(GSGLOBAL *gs, int x, int y, int scale, uint64_t rgba, const char *s)
{
    if (!g_font_ready) { font_init(gs); if (!g_font_ready) return; }
    int cx = x;
    for (; *s; s++) {
        int c = (unsigned char)*s;
        if (c == '\n') {
            cx = x;
            y += 9 * scale;
            continue;
        }
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (c < 32 || c > 95)
            c = '?';
        if (c != ' ') {
            /* sample texel centres: a coordinate exactly on a texel edge can read the neighbouring texel */
            const float half = 0.5f / (float)scale;
            const float u = (float)(((c - 32) % 16) * 8) + half, v = (float)(((c - 32) / 16) * 8) + half;
            gsKit_prim_sprite_texture(gs, &g_font, (float)cx, (float)y, u, v, (float)(cx + 5 * scale), (float)(y + 7 * scale), u + 5.0f, v + 7.0f, OVERLAY_Z, rgba);
        }
        cx += 6 * scale;
    }
}

static void panel(GSGLOBAL *gs, int x0, int y0, int x1, int y1)
{
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_prim_sprite(gs, (float)x0, (float)y0, (float)x1, (float)y1, OVERLAY_Z - 1,
                      GS_SETREG_RGBAQ(0, 0, 0, 0x50, 0));
    /* left enabled: the text sprites below blend on the font's alpha (overlay_draw switches it off at the end) */
}

void overlay_draw(GSGLOBAL *gs, const OverlayStats *st)
{
    char line[96];
    const uint64_t white = GS_SETREG_RGBAQ(0xE0, 0xE0, 0xE0, 0x80, 0);
    const uint64_t green = GS_SETREG_RGBAQ(0x60, 0xFF, 0x60, 0x80, 0);
    const uint64_t amber = GS_SETREG_RGBAQ(0xFF, 0xC0, 0x40, 0x80, 0);
    const int x = 18, step = 9;
    int y = 22;

    panel(gs, 10, 14, 330, 14 + 17 * step + 6 + 6 * step);

    snprintf(line, sizeof line, "COD4PS2 %s %s %dX%d", COD4PS2_VERSION, st->video_pal ? "PAL" : "NTSC", st->width,
             st->height);
    overlay_text(gs, x, y, 1, amber, line); y += step;

    uint64_t fc = st->fps >= 29.0f ? green : amber;
    snprintf(line, sizeof line, "FPS %.1f  FRAME %.1f MS  MAX %.1f MS", st->fps, st->ms_avg, st->ms_max);
    overlay_text(gs, x, y, 1, fc, line); y += step;

    snprintf(line, sizeof line, "FRAME %lu  SIM TICKS %lu", (unsigned long)st->frame, (unsigned long)st->sim_ticks);
    overlay_text(gs, x, y, 1, white, line); y += step;

    snprintf(line, sizeof line, "RAM ABOVE IMAGE %u KIB  ARENAS %u KIB", (unsigned)(mem_heap_probe_bytes() / 1024),
             (unsigned)(mem_arena_total() / 1024));
    overlay_text(gs, x, y, 1, white, line); y += step;

    snprintf(line, sizeof line, "ARENA USED %u KIB  PEAK %u KIB", (unsigned)(mem_arena_used_total() / 1024),
             (unsigned)(mem_arena_peak_total() / 1024));
    overlay_text(gs, x, y, 1, white, line); y += step;

    for (int i = 0; i < ARENA_COUNT; i++) {
        const Arena *a = mem_arena((ArenaId)i);
        if (i == ARENA_FRAME1)
            continue;   /* frame0/frame1 shown together below */
        if (i == ARENA_FRAME0) {
            const Arena *b = mem_arena(ARENA_FRAME1);
            snprintf(line, sizeof line, " FRAME %u/%u KIB PEAK %u", (unsigned)(a->used / 1024),
                     (unsigned)(a->size / 1024), (unsigned)((a->peak > b->peak ? a->peak : b->peak) / 1024));
        } else {
            snprintf(line, sizeof line, " %s %u/%u KIB PEAK %u FAIL %u", a->name, (unsigned)(a->used / 1024),
                     (unsigned)(a->size / 1024), (unsigned)(a->peak / 1024), (unsigned)a->fails);
        }
        overlay_text(gs, x, y, 1, white, line); y += step;
    }

    snprintf(line, sizeof line, "GS VRAM %u/4096 KIB  TEX %u KIB", st->vram_used / 1024, st->vram_tex / 1024);
    overlay_text(gs, x, y, 1, white, line); y += step;

    snprintf(line, sizeof line, "DRAW TRIS %u  QUADS %u CULLED %u", st->draw_tris, st->drawn_quads, st->culled_quads);
    overlay_text(gs, x, y, 1, white, line); y += step;

    snprintf(line, sizeof line, "PAD %s %s", st->pad_connected ? "OK" : "NONE", st->pad_analog ? "ANALOG" : "DIGITAL");
    overlay_text(gs, x, y, 1, st->pad_connected ? green : amber, line); y += step;

    snprintf(line, sizeof line, "FS %s", st->fs_status);
    overlay_text(gs, x, y, 1, white, line); y += step;

    overlay_text(gs, x, y, 1, white, st->net_line); y += step;
    if (st->snap_line[0]) { overlay_text(gs, x, y, 1, white, st->snap_line); y += step; }
    if (st->ent_line[0]) { overlay_text(gs, x, y, 1, white, st->ent_line); y += step; }
    if (st->cmd_line[0]) { overlay_text(gs, x, y, 1, white, st->cmd_line); y += step; }
    overlay_text(gs, x, y, 1, white, st->world_line); y += step;
    overlay_text(gs, x, y, 1, st->golden_line[0] == 'G' && st->golden_line[1] == 'O' ? green : amber, st->golden_line); y += step;

    overlay_text(gs, x, y, 1, white, st->render_line); y += step;
    if (st->world_mode) {
        snprintf(line, sizeof line, "WORLD %u BATCHES  DRAWN %u  TRIS %u OF %u  BACKFACE %u  LEFT %u", st->w_batches_in_view, st->w_batches_drawn,
                 st->w_tris_drawn, st->w_budget, st->w_tris_backface, st->w_tris_over_budget);
        overlay_text(gs, x, y, 1, white, line); y += step;
        snprintf(line, sizeof line, "%s SPAWN %u  CUTOUT %u  DECAL %u  TEX %u/%u  TEXTURED TRIS %u", st->w_tour_on ? "TOUR" : (st->w_walk ? "WALK" : "FREE CAM"), st->w_tour_index, st->w_tris_atest, st->w_tris_decal, st->w_tex_resident, st->w_tex_total, st->w_tris_textured);
        overlay_text(gs, x, y, 1, white, line); y += step;
        snprintf(line, sizeof line, "VU1 BATCHES %u  TRIS %u  CHUNKS %u  EE WAIT MS %.1f", st->w_vu_batches, st->w_vu_tris, st->w_vu_chunks, st->ms_vu);
        overlay_text(gs, x, y, 1, white, line); y += step;
    }
    snprintf(line, sizeof line, "CPU MS SCENE %.1f CULL %.1f XFORM %.1f TRI %.1f (LIST %.1f) FLIP %.1f", st->ms_scene, st->ms_cull, st->ms_xform, st->ms_tri, st->ms_list, st->ms_flip);
    overlay_text(gs, x, y, 1, white, line); y += step;
    snprintf(line, sizeof line, "POS %.1f %.1f %.1f  YAW %.0f PITCH %.0f", st->cam_x, st->cam_y, st->cam_z,
             st->cam_yaw * 57.29578f, st->cam_pitch * 57.29578f);
    overlay_text(gs, x, y, 1, white, line);
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}

/* Minimal in-game HUD: crosshair, a health bar and the player count. width/height are the frame size. */
void overlay_hud(GSGLOBAL *gs, int width, int height, int health, int players, const OverlayLine *lines, unsigned nlines)
{
    if (!g_font_ready) { font_init(gs); if (!g_font_ready) return; }
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    gs->PrimAlphaEnable = GS_SETTING_ON;
    const float cx = (float)width * 0.5f, cy = (float)height * 0.5f;
    const uint64_t cross = GS_SETREG_RGBAQ(0xF0, 0xF0, 0xF0, 0x70, 0);
    gsKit_prim_sprite(gs, cx - 7.0f, cy - 1.0f, cx - 2.0f, cy + 1.0f, OVERLAY_Z, cross);
    gsKit_prim_sprite(gs, cx + 2.0f, cy - 1.0f, cx + 7.0f, cy + 1.0f, OVERLAY_Z, cross);
    gsKit_prim_sprite(gs, cx - 1.0f, cy - 7.0f, cx + 1.0f, cy - 2.0f, OVERLAY_Z, cross);
    gsKit_prim_sprite(gs, cx - 1.0f, cy + 2.0f, cx + 1.0f, cy + 7.0f, OVERLAY_Z, cross);
    const float bx = 24.0f, by = (float)height - 40.0f, bw = 100.0f, bh = 8.0f;
    if (health < 0) health = 0;
    if (health > 100) health = 100;
    gsKit_prim_sprite(gs, bx - 2.0f, by - 2.0f, bx + bw + 2.0f, by + bh + 2.0f, OVERLAY_Z - 1, GS_SETREG_RGBAQ(0, 0, 0, 0x50, 0));
    const int r = health < 50 ? 0xE0 : 0x30, g = health < 30 ? 0x30 : 0xC8;
    gsKit_prim_sprite(gs, bx, by, bx + bw * (float)health * 0.01f, by + bh, OVERLAY_Z, GS_SETREG_RGBAQ(r, g, 0x30, 0x70, 0));
    char t[32];
    snprintf(t, sizeof t, "HEALTH %d", health);
    overlay_text(gs, (int)bx, (int)by - 12, 1, GS_SETREG_RGBAQ(0xE0, 0xE0, 0xE0, 0x80, 0), t);
    snprintf(t, sizeof t, "PLAYERS %d", players);
    overlay_text(gs, (int)(width - 90), 12, 1, GS_SETREG_RGBAQ(0xE0, 0xE0, 0xE0, 0x80, 0), t);
    for (unsigned i = 0; i < nlines; i++)
        overlay_text(gs, lines[i].x, lines[i].y, lines[i].scale, lines[i].rgba, lines[i].text);
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}

/* Text at screen positions with no panel behind it (name tags). */
void overlay_labels(GSGLOBAL *gs, const OverlayLine *lines, unsigned nlines)
{
    if (!g_font_ready) { font_init(gs); if (!g_font_ready) return; }
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    gs->PrimAlphaEnable = GS_SETTING_ON;
    for (unsigned i = 0; i < nlines; i++) overlay_text(gs, lines[i].x, lines[i].y, lines[i].scale, lines[i].rgba, lines[i].text);
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}

void overlay_table(GSGLOBAL *gs, int x0, int y0, int x1, int y1, const OverlayLine *lines, unsigned nlines)
{
    if (!g_font_ready) { font_init(gs); if (!g_font_ready) return; }
    panel(gs, x0, y0, x1, y1);
    for (unsigned i = 0; i < nlines; i++) overlay_text(gs, lines[i].x, lines[i].y, lines[i].scale, lines[i].rgba, lines[i].text);
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}
