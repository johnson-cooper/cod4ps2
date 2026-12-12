/* CoD4PS2 - Milestone 1 test scene: a textured room with crates, camera and a CPU triangle pipeline.
 *
 * This is FOUNDATION code, not the final renderer: vertices are transformed on the EE and drawn
 * through gsKit with affine UVs (large quads are tiled to hide the lack of perspective correction).
 * The planned replacement is VU1 transform + ST/Q texturing driven by prebuilt map packets.
 * The room/crate geometry is a placeholder test level, not Call of Duty 4 content.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_SCENE_H
#define COD4PS2_SCENE_H

#include <gsKit.h>

#include "collision/clp.h"
#include "memory/arena.h"
#include "platform/pad.h"
#include "renderer/rms.h"

typedef struct {
    float x, y, z;
    float yaw, pitch;   /* radians; yaw 0 looks along +Z */
} Camera;

typedef struct {
    unsigned draw_tris, drawn_quads, culled_quads;
    unsigned vram_tex;   /* bytes of GS VRAM taken by scene textures */
    /* world mesh mode (all zero in the placeholder room) */
    unsigned w_batches_in_view, w_batches_drawn, w_tris_drawn, w_tris_backface;
    unsigned w_tris_over_budget, w_tris_atest, w_tris_decal, w_budget;
    unsigned w_cyc_vu;                                          /* EE cycles in VU1 chain submit + wait (last world_draw) */
    unsigned w_vu_tris, w_vu_batches, w_vu_chunks;              /* submitted to the VU1 path in the last world_draw */
    unsigned w_cyc_cull, w_cyc_xform, w_cyc_tri, w_cyc_list;   /* EE cycles per phase of the last world_draw (COP0 Count) */
    unsigned w_tex_resident, w_tex_total, w_tris_textured;
    unsigned w_tour_index;
    int w_tour_on;
    int w_walk;           /* 1 while the player hull is walking with world collision (SQUARE toggles) */
} SceneStats;

/* Switches the scene to the converter-built world mesh (replaces the placeholder room). The camera is a free-flying
 * debug camera (no collision, no gameplay movement) and, until the pad is touched, tours the map's spawn points.
 * Returns 0 if scratch memory could not be allocated. */
int scene_set_world(GSGLOBAL *gs, const Rms *rms, const Clp *clp, Arena *perm);
void scene_unload_world(GSGLOBAL *gs, Arena *perm);   /* drop the world and rewind its VRAM and perm-arena use, ready for another scene_set_world */
int scene_init(GSGLOBAL *gs, Arena *map_arena, Arena *tex_arena);
void scene_camera_init(Camera *c);
/* One fixed simulation tick (dt seconds): look, move, collide. */
void scene_tick(Camera *c, const PadState *pad, float dt);
void scene_draw(GSGLOBAL *gs, const Camera *c, SceneStats *stats);
/* The EE time the last frame's work took, without the wait for the screen: sets how much of a heavy view is drawn. */
void scene_frame_time(float work_ms);
void scene_set_pressure(int held);   /* test: 0 or 1 holds the prop and layer limits at normal or tight, -1 follows the frame time */
int scene_pressure_held(void);
float scene_pressure(void);
/* The speed-ups, each switchable so that their timings can be compared. */
void scene_set_fixes(int setup, int overlap, int clip, int vu1, int lists, int sort);
/* Texture filtering of the mip-mapped world: bilinear if on, else trilinear. */
void scene_set_bilinear(int on);
/* Triangle strips on VU1, from the next level load on. */
void scene_set_strips(int on);
void scene_set_pipe(int on);
void scene_set_clip_vu0(int on);   /* the clip path's camera transform on VU0 (cod4ps2/clip.txt starting with 1) */
/* Feet positions (CoD4 units) of the players in view, before scene_draw: what stands in front of them is not dropped. */
void scene_watch_players(const float (*feet)[3], const uint8_t *lying, unsigned n);
void scene_set_tuning(int react, int cut, int floor_idx);   /* the PERFORMANCE sliders (see scene.c) */
unsigned scene_solid_tri_limit(void);
void scene_set_tri_cap(int on);   /* 0 switches the per view triangle cap off completely */   /* the same in triangles (frame-time driven, drops the farthest first) */
unsigned scene_solid_limit(void);   /* the number of solid batches a view may draw just now */
/* The camera's basis and projection, for other things drawn into the world after scene_draw. */
typedef struct {
    float pos[3], right[3], up[3], fwd[3];   /* scene space: metres, y up, CoD4's y on z */
    float fx, fy, near_z;                    /* focal lengths in pixels, near plane in metres */
    float z_a, z_b;                          /* GS depth = z_a + z_b / view_depth ... */
    int z_min;                               /* ... but never below this */
} SceneView;
void scene_view(const Camera *c, SceneView *out);
/* Flat billboards for other players: feet positions in CoD4 units (x, y, z up). Call after scene_draw. */
void scene_draw_markers(GSGLOBAL *gs, const Camera *c, const float (*feet)[3], unsigned n, float half_w, float height, unsigned rgb);
void scene_set_fov(float deg);   /* horizontal FOV in degrees (default 65), clamped 5..90 */
int scene_project(const Camera *c, const float pos[3], float *sx, float *sy);   /* cod-unit position -> screen px; 0 if behind the camera */

/* As scene_project, also giving the GS depth of a point `pull` CoD4 units nearer the camera than pos, the screen pixels
 * one CoD4 unit covers there and the distance to it in CoD4 units. Returns 0 when pos is behind the camera. */
int scene_project_depth(const Camera *c, const float pos[3], float pull, float *sx, float *sy, int *z, float *px_per_unit, float *dist);

#endif
