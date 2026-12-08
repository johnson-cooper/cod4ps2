/* SPDX-License-Identifier: GPL-3.0-only */
#include "platform/pad.h"

#include <kernel.h>
#include <loadfile.h>
#include <libpad.h>
#include <math.h>
#include <sifrpc.h>
#include <stdio.h>
#include <string.h>


static char g_padbuf[256] __attribute__((aligned(64)));
static int g_ready;
static uint16_t g_prev;

static int load_rom(const char *name)
{
    int id = SifLoadModule(name, 0, NULL);
    if (id < 0)
        printf("pad: %s failed (%d)\n", name, id);
    return id >= 0;
}

int pad_init(int have_modules)
{
    SifInitRpc(0);
    /* BIOS-resident modules: present on every retail console and in PCSX2's BIOS. */
    if (!have_modules && (!load_rom("rom0:SIO2MAN") || !load_rom("rom0:PADMAN")))
        return 0;

    if (padInit(0) != 1) {
        printf("pad: padInit failed\n");
        return 0;
    }
    if (!padPortOpen(0, 0, g_padbuf)) {
        printf("pad: padPortOpen failed\n");
        return 0;
    }
    g_ready = 1;
    return 1;
}

/* One stick: a radial dead zone (a square one snaps small diagonal motion onto an axis), rescaled so the output still reaches 1.0 at
 * full deflection, and clamped to the unit circle because a real stick's corners read past 1. Raw 0..255 with 127.5 as centre. */
static void shape2(int rx, int ry, float deadzone, float *ox, float *oy)
{
    const float vx = ((float)rx - 127.5f) / 127.5f, vy = ((float)ry - 127.5f) / 127.5f;
    float m = sqrtf(vx * vx + vy * vy);
    if (m <= deadzone) { *ox = 0.0f; *oy = 0.0f; return; }
    if (m > 1.0f) { *ox = vx / m; *oy = vy / m; return; }
    const float k = (m - deadzone) / (1.0f - deadzone) / m;
    *ox = vx * k;
    *oy = vy * k;
}

void pad_poll(PadState *out, float deadzone)
{
    memset(out, 0, sizeof *out);
    if (!g_ready)
        return;

    int state = padGetState(0, 0);
    { static int last_state = -1; if (state != last_state) { last_state = state; printf("pad: state %d\n", state); } }
    if (state != PAD_STATE_STABLE && state != PAD_STATE_FINDCTP1)
        return;

    struct padButtonStatus pb;
    if (!padRead(0, 0, &pb))
        return;
    out->connected = 1;
    { static int last_mode = -99; int m = padInfoMode(0, 0, PAD_MODECURID, 0); if (m != last_mode) { last_mode = m; printf("pad: mode %d\n", m); } }

    /* Ask for analog (DualShock) mode once the pad is stable; digital pads just report buttons. */
    int mode = padInfoMode(0, 0, PAD_MODECURID, 0);
    if (mode == PAD_TYPE_DIGITAL) {
        padSetMainMode(0, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);
    }
    out->analog = (mode == PAD_TYPE_DUALSHOCK);

    uint16_t raw = (uint16_t)~pb.btns;   /* libpad reports 0 = pressed */
    uint16_t b = 0;
    if (raw & PAD_SELECT)   b |= PB_SELECT;
    if (raw & PAD_L3)       b |= PB_L3;
    if (raw & PAD_R3)       b |= PB_R3;
    if (raw & PAD_START)    b |= PB_START;
    if (raw & PAD_UP)       b |= PB_UP;
    if (raw & PAD_RIGHT)    b |= PB_RIGHT;
    if (raw & PAD_DOWN)     b |= PB_DOWN;
    if (raw & PAD_LEFT)     b |= PB_LEFT;
    if (raw & PAD_L2)       b |= PB_L2;
    if (raw & PAD_R2)       b |= PB_R2;
    if (raw & PAD_L1)       b |= PB_L1;
    if (raw & PAD_R1)       b |= PB_R1;
    if (raw & PAD_TRIANGLE) b |= PB_TRIANGLE;
    if (raw & PAD_CIRCLE)   b |= PB_CIRCLE;
    if (raw & PAD_CROSS)    b |= PB_CROSS;
    if (raw & PAD_SQUARE)   b |= PB_SQUARE;

    out->down = b;
    out->pressed = (uint16_t)(b & ~g_prev);
    g_prev = b;

    if (out->analog) {
        shape2(pb.ljoy_h, pb.ljoy_v, deadzone, &out->lx, &out->ly);
        out->ly = -out->ly;
        shape2(pb.rjoy_h, pb.rjoy_v, deadzone, &out->rx, &out->ry);
        out->ry = -out->ry;
    } else {   /* a digital pad: the D-pad stands in for the left stick (no look control without a right stick) */
        out->lx = (float)((b & PB_RIGHT) != 0) - (float)((b & PB_LEFT) != 0);
        out->ly = (float)((b & PB_UP) != 0) - (float)((b & PB_DOWN) != 0);
    }
}
