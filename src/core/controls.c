/* SPDX-License-Identifier: GPL-3.0-only */
#include "core/controls.h"

#include <math.h>

void controls_stick(float x, float y, int deadzone, int curve, float *ox, float *oy)
{
    const float dz = (float)deadzone * 0.01f;
    const float m = sqrtf(x * x + y * y);
    if (m <= dz || m <= 0.0f) { *ox = 0.0f; *oy = 0.0f; return; }
    float out = m >= 1.0f ? 1.0f : (m - dz) / (1.0f - dz);
    if (curve == CURVE_SMOOTH) out *= sqrtf(out);   /* out to the power 1.5 */
    else if (curve == CURVE_PRECISE) out *= out;
    *ox = x * (out / m);
    *oy = y * (out / m);
}

int controls_deflection(float x, float y)
{
    const int v = (int)(sqrtf(x * x + y * y) * 100.0f + 0.5f);
    return v > 100 ? 100 : v;
}

static uint16_t swap(uint16_t in, uint16_t out, uint16_t a, uint16_t b)
{
    out = (uint16_t)(out & ~(a | b));
    if (in & a) out |= b;
    if (in & b) out |= a;
    return out;
}

uint16_t controls_buttons(int layout, uint16_t in)
{
    uint16_t out = in;
    if (layout == LAYOUT_TACTICAL) out = swap(in, out, PB_CIRCLE, PB_R3);
    else if (layout == LAYOUT_BUMPER_JUMPER) out = swap(in, out, PB_L1, PB_CROSS);
    else if (layout == LAYOUT_SWAPPED_TRIGGERS) {
        out = swap(in, out, PB_L1, PB_L2);
        out = swap(in, out, PB_R1, PB_R2);
    }
    return out;
}

void controls_apply(ControlState *c, const Profile *p, PadState *pad, int playing, int scoped, int server_sprints)
{
    float mx = pad->lx, my = pad->ly, ax = pad->rx, ay = pad->ry;
    if (p->southpaw && pad->analog) { mx = pad->rx; my = pad->ry; ax = pad->lx; ay = pad->ly; }
    controls_stick(mx, my, p->deadzone_move, CURVE_LINEAR, &pad->lx, &pad->ly);
    controls_stick(ax, ay, p->deadzone_look, p->look_curve, &pad->rx, &pad->ry);
    pad->down = controls_buttons(p->button_layout, pad->down);
    pad->pressed = controls_buttons(p->button_layout, pad->pressed);

    if (!playing) { c->aiming = c->sprinting = c->server_ran = 0; return; }

    if (p->aim_toggle) {
        if (pad->pressed & PB_L2) {
            c->aiming = !c->aiming;
            if (!c->aiming) pad->pressed = (uint16_t)(pad->pressed & ~PB_L2);
        }
        /* switching weapon or setting off to sprint lowers the sights */
        if ((pad->pressed & (PB_TRIANGLE | PB_LEFT | PB_RIGHT)) || ((pad->pressed & PB_L3) && !scoped)) c->aiming = 0;
        pad->down = (uint16_t)((pad->down & ~PB_L2) | (c->aiming ? PB_L2 : 0));
    } else c->aiming = 0;

    if (!p->sprint_toggle) { c->sprinting = c->server_ran = 0; return; }
    const int aim = (pad->down & PB_L2) != 0;
    if ((pad->pressed & PB_L3) && !aim) {
        c->sprinting = !c->sprinting;
        c->server_ran = 0;
        if (!c->sprinting) pad->pressed = (uint16_t)(pad->pressed & ~PB_L3);
    }
    if (c->sprinting) {
        if (pad->ly < 0.5f || aim || (pad->down & (PB_R1 | PB_R2 | PB_L1 | PB_R3)) || (pad->pressed & (PB_CIRCLE | PB_SQUARE)))
            c->sprinting = 0;
        else if (server_sprints) c->server_ran = 1;
        else if (c->server_ran) c->sprinting = 0;   /* out of breath, or stopped by something: press again */
    }
    if (!aim) pad->down = (uint16_t)((pad->down & ~PB_L3) | (c->sprinting ? PB_L3 : 0));   /* aiming: L3 is the breath */
}
