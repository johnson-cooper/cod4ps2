/* CoD4PS2 - other players: a body per team with a handful of baked poses (cod4ps2-convert players, PLM1 files).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PLAYERS_H
#define COD4PS2_PLAYERS_H

#include <gsKit.h>

#include "memory/arena.h"
#include "renderer/scene.h"

enum { PLAYER_STAND = 0, PLAYER_CROUCH, PLAYER_PRONE, PLAYER_DEAD };

typedef struct {
    float origin[3];   /* feet, CoD4 units (z up) */
    float yaw;         /* degrees */
    float phase;       /* position in the walk cycle, 0..1 */
    int moving, stance, axis;
    float fall;        /* PLAYER_DEAD: 0 just hit .. 1 lying */
    int firing;        /* draw a muzzle flash */
} PlayerPose;

int players_init(GSGLOBAL *gs, Arena *perm);               /* reserve buffers and VRAM; before the first world load */
void players_load(GSGLOBAL *gs, const char *map);          /* the bodies of this map's factions; quiet if there is no file */
/* Draws the players nearest first, after the world. `drawn` (n entries) is set to 1 for every player that needs no
 * stand-in (drawn, or out of view); returns the triangles sent to the GS. */
/* 0 when a body at `origin` (CoD4 units, at the feet) cannot be on screen: players_draw would leave it out anyway. */
int players_in_view(const Camera *c, const float origin[3]);
unsigned players_draw(GSGLOBAL *gs, const Camera *c, const PlayerPose *p, unsigned n, uint8_t *drawn);

#endif
