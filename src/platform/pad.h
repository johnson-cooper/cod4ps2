/* CoD4PS2 - DualShock 2 input.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PAD_H
#define COD4PS2_PAD_H

#include <stdint.h>

/* Button bits (1 = pressed), independent of libpad's inverted mask. */
enum {
    PB_SELECT = 1 << 0, PB_L3 = 1 << 1, PB_R3 = 1 << 2, PB_START = 1 << 3,
    PB_UP = 1 << 4, PB_RIGHT = 1 << 5, PB_DOWN = 1 << 6, PB_LEFT = 1 << 7,
    PB_L2 = 1 << 8, PB_R2 = 1 << 9, PB_L1 = 1 << 10, PB_R1 = 1 << 11,
    PB_TRIANGLE = 1 << 12, PB_CIRCLE = 1 << 13, PB_CROSS = 1 << 14, PB_SQUARE = 1 << 15,
};

typedef struct {
    uint16_t down;      /* currently held */
    uint16_t pressed;   /* went down this poll */
    float lx, ly, rx, ry;   /* -1..1, +y = stick pushed up/forward; raw from pad_poll, shaped by controls_apply */
    int connected;      /* a pad answered and is stable */
    int analog;         /* analog mode active */
} PadState;

/* Opens port 0 slot 0, loading the BIOS pad modules unless SIO2MAN and PADMAN are loaded already. 1 on success. */
int pad_init(int have_modules);
void pad_poll(PadState *out);
/* The vibration motors: the small one is on or off, the big one 0..255. Does nothing on a pad without them. */
void pad_rumble(int small, int big);

#endif
