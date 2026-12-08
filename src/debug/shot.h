/* CoD4PS2 - frame capture for checking the renderer.
 *
 * If cod4ps2/view.txt exists, the camera is held at each of its poses in turn ("x y z yaw pitch" per line, map units and
 * degrees) and the finished frame is written to cod4ps2/shotNN.tga. Without the file nothing here does anything.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_SHOT_H
#define COD4PS2_SHOT_H

#include <gsKit.h>

#include "memory/arena.h"
#include "renderer/scene.h"

void shot_init(Arena *scratch);   /* reads the pose list; 'scratch' is rewound before returning */
int shot_active(void);
void shot_camera(Camera *c);      /* the pose being captured */
void shot_after_flip(GSGLOBAL *gs);

#endif
