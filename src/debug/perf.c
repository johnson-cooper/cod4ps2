/* CoD4PS2 - see perf.h. SPDX-License-Identifier: GPL-3.0-only */
#include "debug/perf.h"

#include <stdio.h>

#include "core/common.h"
#include "debug/overlay.h"

#define WINDOW 60u

static uint32_t g_now[PERF_N];
static float g_sum[PERF_N], g_shown[PERF_N];
static float g_max, g_max_shown;
static unsigned g_frames;

void perf_add(int slot, uint32_t cycles) { g_now[slot] += cycles; }
uint32_t perf_pending(int slot) { return g_now[slot]; }

void perf_frame_end(void)
{
    const float k = 1000.0f / (float)EE_HZ;
    for (int i = 0; i < PERF_N; i++) g_sum[i] += (float)g_now[i] * k;
    if ((float)g_now[PERF_FRAME] * k > g_max) g_max = (float)g_now[PERF_FRAME] * k;
    for (int i = 0; i < PERF_N; i++) g_now[i] = 0;
    if (++g_frames < WINDOW) return;
    for (int i = 0; i < PERF_N; i++) { g_shown[i] = g_sum[i] / (float)WINDOW; g_sum[i] = 0.0f; }
    g_max_shown = g_max;
    g_max = 0.0f;
    g_frames = 0;
}

void perf_draw(GSGLOBAL *gs, int no_pixels, const char *fixes, unsigned batches, unsigned tris, unsigned limit, unsigned left)
{
    const float *m = g_shown;
    float other = m[PERF_WORLD] - (m[PERF_CULL] + m[PERF_CHAIN] + m[PERF_CLIP] + m[PERF_PROPS] + m[PERF_WAIT_DMA] + m[PERF_WAIT_VU] + m[PERF_FLUSH] + m[PERF_IN_WAIT]);
    if (other < 0.0f) other = 0.0f;
    OverlayLine l[9];
    snprintf(l[0].text, sizeof l[0].text, "%s %s FIX %s", no_pixels ? "NO PIXELS" : "TIMING", COD4PS2_VERSION, fixes);
    snprintf(l[1].text, sizeof l[1].text, "FRAME %.1f  FPS %.1f  MAX %.0f", (double)m[PERF_FRAME],
             (double)(m[PERF_FRAME] > 0.0f ? 1000.0f / m[PERF_FRAME] : 0.0f), (double)g_max_shown);
    snprintf(l[2].text, sizeof l[2].text, "LOGIC %.1f  WORLD %.1f", (double)m[PERF_LOGIC], (double)m[PERF_WORLD]);
    snprintf(l[3].text, sizeof l[3].text, " CULL %.1f CHAIN %.1f CLIP %.1f", (double)m[PERF_CULL], (double)m[PERF_CHAIN], (double)m[PERF_CLIP]);
    snprintf(l[4].text, sizeof l[4].text, " PROPS %.1f OTHER %.1f", (double)m[PERF_PROPS], (double)other);
    snprintf(l[5].text, sizeof l[5].text, " WAIT VU %.1f DMA %.1f END %.1f", (double)m[PERF_WAIT_VU], (double)m[PERF_WAIT_DMA], (double)m[PERF_WAIT_END]);
    snprintf(l[6].text, sizeof l[6].text, "TRACE %.1f(%.1f) PLYR %.1f GUN %.1f", (double)m[PERF_TRACE], (double)m[PERF_IN_WAIT], (double)m[PERF_PLAYERS],
             (double)m[PERF_GUN]);
    snprintf(l[7].text, sizeof l[7].text, "HUD %.1f SEND %.1f VSYNC %.1f", (double)m[PERF_HUD], (double)m[PERF_GS_SEND], (double)m[PERF_VSYNC]);
    snprintf(l[8].text, sizeof l[8].text, "B %u T %u LIM %u LEFT %u", batches, tris, limit, left);
    for (int i = 0; i < 9; i++) {
        l[i].x = 24;
        l[i].y = 56 + 18 * i;
        l[i].scale = 2;
        l[i].rgba = GS_SETREG_RGBAQ(0xE0, 0xE0, 0xE0, 0x80, 0);
    }
    overlay_table(gs, 16, 50, 496, 56 + 18 * 9 + 2, l, 9);
}
