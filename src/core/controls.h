/* CoD4PS2 - the player's control settings applied to the pad: stick dead zones, look curve, stick and button layouts,
 * and aiming or sprinting by toggle. Portable (tests/network/test_master.c).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_CONTROLS_H
#define COD4PS2_CONTROLS_H

#include <stdint.h>

#include "platform/pad.h"
#include "ui/profile.h"

enum { CURVE_LINEAR = 0, CURVE_SMOOTH, CURVE_PRECISE, CURVE_COUNT };
enum { LAYOUT_DEFAULT = 0, LAYOUT_TACTICAL, LAYOUT_BUMPER_JUMPER, LAYOUT_SWAPPED_TRIGGERS, LAYOUT_COUNT };

/* What the toggles remember between frames. Zero it to start. */
typedef struct {
    int aiming;          /* aim is toggled on */
    int sprinting;       /* sprint is toggled on */
    int server_ran;      /* the server has shown that sprint under way */
} ControlState;

/* One stick, raw -1..1 each way: a radial dead zone of `deadzone` percent (a square one snaps small diagonal motion
 * onto an axis), rescaled so full deflection still gives 1, held to the unit circle, then bent by the curve. */
void controls_stick(float x, float y, int deadzone, int curve, float *ox, float *oy);
/* How far a raw stick is from its centre, 0..100. */
int controls_deflection(float x, float y);
/* The button each held button acts as under a layout: layouts swap pairs, so this is its own inverse. */
uint16_t controls_buttons(int layout, uint16_t buttons);
/* Turns the raw pad into what the game acts on, in place. `playing`: alive and no menu up (else the toggles drop);
 * `scoped`: looking through a scope, where L3 holds the breath; `server_sprints`: the server says the player runs. */
void controls_apply(ControlState *c, const Profile *p, PadState *pad, int playing, int scoped, int server_sprints);

#endif
