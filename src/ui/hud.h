/* CoD4PS2 - the in-game HUD, drawn with the original art and fonts (ui/art; without ui.hud it falls back to the
 * built-in font and words in place of icons).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_HUD_H
#define COD4PS2_HUD_H

#include <gsKit.h>
#include <stddef.h>
#include <stdint.h>

#include "network/session.h"

typedef struct {
    const Session *s;
    uint32_t now;            /* ms */
    const char *gametype;    /* "dm", "war", "sd", ... or "" when not known */
    int32_t time_left;       /* ms of the match, or -1 */
    int clip, stock;         /* the held weapon's rounds, or -1 */
    unsigned weapon;         /* our number of the held weapon, or 0 */
    int frags, specials;     /* grenades left, or -1 when none is carried */
    int special_smoke;       /* the special grenade carried is smoke */
    const char *dpad;        /* what the d-pad slots hold, or "" */
    int32_t xp;              /* the player's experience, for the gain and promotion notices */
} HudState;

/* weapons.nam (our weapons, one a line from number 1); stays in memory. */
void hud_set_weapons(const char *names, size_t len);
/* "m4_acog_mp" of our weapon number n, or "" */
void hud_weapon_name(unsigned n, char *out, size_t cap);

void hud_draw(GSGLOBAL *gs, const HudState *h);
void hud_feed(GSGLOBAL *gs, const Session *s, uint32_t now);
void hud_scoreboard(GSGLOBAL *gs, const Session *s, const char *gametype);

#endif
