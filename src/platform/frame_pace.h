/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_FRAME_PACE_H
#define COD4PS2_FRAME_PACE_H

#include <stdint.h>

typedef struct {
    uint32_t last;
    unsigned ready, window, slow, calm, hold, pending;
} FramePace;

/* Count actual flip intervals rounded to fields. Work near the edge of
 * a field can still present every sync. Do not request an extra wait for
 * those frames. Once held, only unpadded work can signal recovery. */
static inline void frame_pace_update(FramePace *s, uint32_t flip, uint32_t work, uint32_t field)
{
    const uint32_t dt = flip - s->last;
    s->last = flip;
    if (!s->ready) {
        s->ready = 1;
        return;
    }
    if (s->hold) {
        s->calm = work < field * 2u / 3u ? s->calm + 1u : 0u;
        if (s->calm >= 120u) {
            s->hold = 0;
            s->calm = 0;
        }
    } else {
        /* A burst can end just before the window closes. If flips are
         * already on time, require another miss before starting a hold.
         * Fifteen consecutive clean flips retire the pending decision. */
        const unsigned late = dt >= field + field / 2u;
        if (s->pending) {
            if (late) {
                s->hold = 1;
                s->pending = s->window = s->slow = s->calm = 0;
                return;
            }
            s->pending--;
        }
        s->slow += late;
        s->calm = late ? 0u : s->calm + 1u;
        if (++s->window == 60u) {
            if (s->slow >= 6u && s->calm < 15u) {
                if (late) s->hold = 1;
                else s->pending = 15u - s->calm;
            }
            s->window = s->slow = s->calm = 0;
        }
    }
}

#endif
