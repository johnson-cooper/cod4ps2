/* CoD4PS2 - standing ground/air player movement on the static world (subset of cod4-decomp sim::pm).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PM_STAND_H
#define COD4PS2_PM_STAND_H

#include <stdint.h>

#include "collision/clp.h"

typedef struct {
    float origin[3];         /* feet centre, CoD4 units */
    float velocity[3];
    float old_velocity[2];
    int grounded;            /* ps.ground_entity_num != NONE */
    int32_t command_time;    /* ms */
    int32_t jump_time;       /* ms */
    int crouched;            /* 1 = crouch stance (hull 50 high, eye 40, speed x0.65) */
    int prone;               /* 1 = prone (hull 30 high, eye 11, speed x0.15); crouched is 0 then */
    int jump_held;           /* jump button state of the previous command (no auto-repeat) */
    int sprinting;           /* pmf SPRINTING: x1.5 ground speed, strafe x0.667, forces the standing stance */
    int32_t sprint_start, sprint_end, sprint_start_max;   /* sprint_state: budget in ms (4000), times of the last start / end */
    int32_t sprint_max;      /* the whole budget in ms when a perk changes it; 0 = the stock 4000 */
    int sprint_delay, sprint_up_required, prev_sprint;    /* recharge delay flag; the button must be released after an end; last command's button */
} PmState;

typedef struct {
    int8_t forward, right;   /* -127..127 */
    uint8_t jump, crouch;    /* buttons */
    float yaw_deg;           /* view yaw in CoD4 degrees (0 = +x, counter-clockwise) */
    int32_t server_time;     /* ms: the state advances to this time */
    uint8_t sprint;          /* sprint button (after the older fields so existing initialisers keep working) */
    uint8_t prone;           /* prone button */
    float speed_scale;       /* held weapon, aiming and server multipliers on the ground speed; 0 means 1 */
} PmCmd;

/* Eye height above the origin for the current stance (the original eases between stances over ~300 ms; here it snaps). */
float pm_stand_eye(const PmState *ps);
void pm_stand_init(PmState *ps, const float origin[3], int32_t time_ms);
/* Advances ps to cmd->server_time in steps of at most 66 ms (Pmove). */
void pm_stand_run(const Clp *clp, PmState *ps, const PmCmd *cmd);

#endif
