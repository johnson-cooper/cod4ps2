/* CoD4PS2 - sight lines against the world: only "blocked or not", which can stop at the first hit. The answer is
 * that of clp_box_trace with a zero box (fraction < 1 and not start_solid); tests/assets/test_sight.c compares them.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_CLP_TRACE_H
#define COD4PS2_CLP_TRACE_H

#include "collision/clp.h"

#define CLP_NO_HINT 0xFFFFFFFFu

#define CLP_SIGHT_NEAR 256u

/* The brushes near the eye, kept between calls. Zero it once, and again when another map is loaded. */
typedef struct {
    const ClpBrush *brushes;
    int32_t mask;
    float at[3];
    unsigned n;
    uint16_t list[CLP_SIGHT_NEAR];
    uint8_t world[8192];   /* a bit for each brush the world tree lists */
} ClpSight;

/* 1 when no brush of `mask` contains the eye p. Ask once, then use the answer for every line from it. */
int clp_sight_clear(const Clp *c, ClpSight *s, const float p[3], int32_t mask);

/* 1 when the line from start to end is blocked. `clear` is clp_sight_clear(start): without it the whole trace is run.
 * `hint` (may be NULL) holds what blocked this line last time (a brush or a terrain triangle), tried before the tree
 * walk and updated. It starts as CLP_NO_HINT and belongs to one map.
 * *walked (may be NULL) is incremented when the tree had to be walked. */
int clp_sight_blocked(const Clp *c, const float start[3], const float end[3], int32_t mask, int clear, uint32_t *hint, unsigned *walked);

#endif
