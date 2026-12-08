/* CoD4PS2 - on-screen diagnostics (5x7 bitmap font drawn as GS sprites).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_OVERLAY_H
#define COD4PS2_OVERLAY_H

#include <gsKit.h>

#include "core/common.h"

typedef struct {
    float fps;           /* averaged over the last second */
    float ms_avg, ms_max;
    uint32_t frame;
    uint32_t sim_ticks;
    unsigned draw_tris;
    unsigned culled_quads;
    unsigned drawn_quads;
    unsigned vram_used;     /* bytes of GS VRAM allocated (buffers + textures) */
    unsigned vram_tex;      /* of which textures */
    int pad_connected, pad_analog;
    const char *fs_status;
    char net_line[96];
    char snap_line[96];
    char ent_line[96];
    char cmd_line[96];      /* newest reliable command from the server */     /* newest server snapshot (player state) */      /* network / connection state */
    char world_line[96];    /* pack/collision load result */
    char golden_line[96];   /* golden point-contents check result */
    char render_line[96];   /* render-mesh load result */
    int world_mode;         /* 1 when the world mesh is drawn */
    unsigned w_batches_in_view, w_batches_drawn, w_tris_drawn, w_tris_backface, w_budget, w_tris_over_budget, w_tris_atest, w_tris_decal, w_tour_index;
    unsigned w_vu_batches, w_vu_tris, w_vu_chunks;
    float ms_vu;
    float ms_scene, ms_cull, ms_xform, ms_tri, ms_list, ms_flip;   /* EE time per phase, from COP0 Count (emulator or hardware, whichever runs it) */
    unsigned w_tex_resident, w_tex_total, w_tris_textured;
    int w_tour_on, w_walk;
    int video_pal;
    int width, height;
    float cam_x, cam_y, cam_z, cam_yaw, cam_pitch;
} OverlayStats;

typedef struct { int x, y, scale; uint32_t rgba; char text[48]; } OverlayLine;
void overlay_hud(GSGLOBAL *gs, int width, int height, int health, int players, const OverlayLine *lines, unsigned nlines);
void overlay_text(GSGLOBAL *gs, int x, int y, int scale, uint64_t rgba, const char *s);
void overlay_draw(GSGLOBAL *gs, const OverlayStats *st);
void overlay_font_reset(void);
/* A dimmed rectangle with `lines` on top (the scoreboard). */
void overlay_labels(GSGLOBAL *gs, const OverlayLine *lines, unsigned nlines);   /* name tags: text only */
void overlay_table(GSGLOBAL *gs, int x0, int y0, int x1, int y1, const OverlayLine *lines, unsigned nlines);

#endif
