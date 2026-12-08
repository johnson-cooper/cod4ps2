/* CoD4PS2 - small effects: the muzzle flash, explosions, smoke clouds and screen washes.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_FX_H
#define COD4PS2_FX_H

#include <gsKit.h>
#include <stdint.h>

#include "renderer/scene.h"

/* A muzzle flash: an additive star centred on (x, y) in screen pixels, `radius` pixels across its long rays, at GS
 * depth z. `seed` varies its angle from shot to shot. */
void fx_flash(GSGLOBAL *gs, float x, float y, float radius, int z, uint32_t seed);

enum { FX_FRAG = 1, FX_SMOKE = 2, FX_FLASHBANG = 3, FX_CONCUSSION = 4 };   /* the explosive kinds of weapons.tbl; others look like FX_FRAG */

/* Starts an effect that is `age` ms old at `now`, once per key. Returns 1 when it is new and recent enough to be heard. */
int fx_add(unsigned kind, uint32_t key, const float pos[3], uint32_t now, uint32_t age);
void fx_clear(void);
/* Draws the live effects: after the world and players, before the held weapon. */
void fx_draw(GSGLOBAL *gs, const Camera *c, uint32_t now);
/* The streak of a knife swing across the view: t 0..1 through the swing. */
void fx_slash(GSGLOBAL *gs, float t);
/* A full-screen blend towards (r, g, b); alpha 0..128. */
void fx_wash(GSGLOBAL *gs, unsigned r, unsigned g, unsigned b, unsigned alpha);

#endif
