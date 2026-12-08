/* CoD4PS2 - first-person weapon: draws the posed hands-and-gun mesh of the held weapon (cod4ps2/vm/w<index>.vmd,
 * written by cod4ps2-convert viewmodels; layout in tools/asset_converter/src/viewmodel.rs). The mesh has a hip pose,
 * an aiming pose and samples of the original reload and sprint animations; movement between hip and aim, the recoil kick and the
 * raise dips are done here, not by the original animations.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_VIEWMODEL_H
#define COD4PS2_VIEWMODEL_H

#include <gsKit.h>

#include "memory/arena.h"

/* Reserves the EE buffers (from 'perm') and the GS texture memory. Call once, before the first world load. */
int viewmodel_init(GSGLOBAL *gs, Arena *perm);

/* Loads the mesh of this weapon index if it is not the loaded one (0 unloads). A missing or bad file draws nothing.
 * camo: 0 plain, 1..6 a camouflage (cod4ps2/vm/w<index>_c<camo>.vmc patches the plain file); none such shows plain. */
void viewmodel_select(GSGLOBAL *gs, unsigned weapon, unsigned camo);

/* Draws over the finished world. fov: horizontal degrees; aim 0 hip .. 1 sights; kick 0..1 recoil; lower 0..1 dipped;
 * reload: progress 0..1 through the reload animation, negative when not reloading; sprint: what viewmodel_sprint gave;
 * swing: progress 0..1 through a knife swing, negative when none.
 * Returns the triangles submitted. */
unsigned viewmodel_draw(GSGLOBAL *gs, float fov, float aim, float kick, float lower, float reload, float sprint, float swing);

/* Where among its sprint samples the loaded weapon is, to be called every frame it is drawn; negative when it is not
 * sprinting (or has no sprint animation). */
float viewmodel_sprint(int sprinting, uint32_t now_ms);
int viewmodel_has_sprint(void);

/* Reload duration in milliseconds of the loaded mesh, or 0 when it has no reload animation. */
/* The muzzle flash of the weapon just drawn (same fov, aim and kick as viewmodel_draw). */
void viewmodel_flash(GSGLOBAL *gs, float fov, float aim, float kick, uint32_t seed);
unsigned viewmodel_reload_ms(int empty);

#endif
