/* CoD4PS2 - display/GS initialisation (gsKit as the thin GS layer for now).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_GFX_H
#define COD4PS2_GFX_H

#include <gsKit.h>
#include <stdint.h>

#define SCREEN_W 512
#define SCREEN_H 448

GSGLOBAL *gfx_init(void);
/* Which screen clear gfx_begin_frame uses. */
void gfx_set_narrow_clear(int on);
void gfx_begin_frame(GSGLOBAL *gs, uint64_t clear_rgba);
uint32_t gfx_end_frame(GSGLOBAL *gs, int hold_30hz);   /* hold_30hz: wait one extra vertical blank so every frame lasts two */   /* kicks the queue, waits vsync, flips */
unsigned gfx_vram_used(const GSGLOBAL *gs);   /* bytes below the texture pointer + allocated textures */

#endif
