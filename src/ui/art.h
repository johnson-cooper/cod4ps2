/* CoD4PS2 - the HUD and menu art and fonts of ui.hud (cod4ps2-convert hud, from the user's own install). Without that
 * file every call does nothing and art_ok() is 0, and the caller draws with the built-in font.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_ART_H
#define COD4PS2_ART_H

#include <gsKit.h>
#include <stdint.h>

#include "memory/arena.h"

enum { ART_NORMAL = 0, ART_BIG = 1 };   /* the two fonts: 16 and 24 lines high */

/* Reads the resident part of the file `path`, less its pixels, into the arena and hands the tables to ui/progress. Returns 1 if usable. */
int art_load(const char *path, Arena *arena);
int art_ok(void);
/* Video memory was rewound (a level change): upload again at the next use. */
void art_reset(void);
/* Whether a sprite of that name exists. */
int art_has(const char *name);
/* A sprite stretched to w x h, tinted (0x80 in each part draws it as it is). Returns 0 if there is no such sprite. */
int art_sprite(GSGLOBAL *gs, const char *name, float x, float y, float w, float h, u64 rgba);
/* A weapon picture (the preview name of its item), read from the file when first shown. */
int art_preview(GSGLOBAL *gs, const char *name, float x, float y, float w, float h);
/* Text with its top left at x, y. Returns the width drawn. */
int art_text(GSGLOBAL *gs, int font, int x, int y, u64 rgba, const char *s);
int art_text_width(int font, const char *s);
/* The same with a dark copy one pixel down and right, for text over the world. */
int art_shadow_text(GSGLOBAL *gs, int font, int x, int y, u64 rgba, const char *s);
/* A flat rectangle, blended (alpha 0x80 is opaque). */
void art_rect(GSGLOBAL *gs, float x0, float y0, float x1, float y1, u64 rgba);

#endif
