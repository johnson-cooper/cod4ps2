/* CoD4PS2 - see perf.h. SPDX-License-Identifier: GPL-3.0-only */
#include "debug/perf.h"
#include "debug/bench.h"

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
    {   /* the same numbers as the panel, to the log every fifth second (emulator or a serial console) */
        static unsigned windows;
        if (++windows % 5u == 0u && !bench_active()) {
            const float per_ms = (float)EE_HZ / 1000.0f;
            const float *m = g_shown;
            printf("perf: frame %.1f world %.1f clip %.1f (xform %.1f tri %.1f) trace %.1f (in waits %.1f) %.0f lines %.0f players, wait vu %.1f players %.1f%s",
                   (double)m[PERF_FRAME], (double)m[PERF_WORLD], (double)m[PERF_CLIP], (double)m[PERF_CLIP_X], (double)m[PERF_CLIP_T], (double)m[PERF_TRACE],
                   (double)m[PERF_IN_WAIT], (double)(m[PERF_NTRACE] * per_ms), (double)(m[PERF_NSEEK] * per_ms), (double)m[PERF_WAIT_VU], (double)m[PERF_PLAYERS], "\n");
            printf("perf: bodies xform %.1f ms (%.0f verts) tri loop and send %.1f ms (%.0f tris tested)\n", (double)m[PERF_PL_V], (double)(m[PERF_PL_NV] * per_ms), (double)m[PERF_PL_T], (double)(m[PERF_PL_NT] * per_ms));
            printf("perf: clip path %.0f verts transformed, %.0f rejected by the VU1 rule, %.0f triangles clipped\n", (double)(m[PERF_XV] * per_ms), (double)(m[PERF_XVIOL] * per_ms), (double)(m[PERF_XTRI] * per_ms));
        }
    }
}

static int g_opt_body, g_opt_clip, g_opt_cull, g_opt_stag, g_opt_far, g_opt_tight;
void perf_set_options(int body_vu0, int clip_vu0, int cluster_cull, int trace_stagger, int mid_body, int tight) { g_opt_far = mid_body; g_opt_tight = tight; g_opt_body = body_vu0; g_opt_clip = clip_vu0; g_opt_cull = cluster_cull; g_opt_stag = trace_stagger; }

void perf_draw(GSGLOBAL *gs, int no_pixels, unsigned batches, unsigned tris, unsigned limit, unsigned tri_limit, unsigned left)
{
    const float *m = g_shown;
    float other = m[PERF_WORLD] - (m[PERF_CULL] + m[PERF_CHAIN] + m[PERF_CLIP] + m[PERF_PROPS] + m[PERF_WAIT_DMA] + m[PERF_WAIT_VU] + m[PERF_FLUSH] + m[PERF_IN_WAIT]);
    if (other < 0.0f) other = 0.0f;
    OverlayLine l[12];
    snprintf(l[0].text, sizeof l[0].text, "%s %s B%d C%d K%d S%d M%d D%d", no_pixels ? "NO PIXELS" : "TIMING", COD4PS2_VERSION, g_opt_body, g_opt_clip, g_opt_cull, g_opt_stag, g_opt_far, g_opt_tight);
    snprintf(l[1].text, sizeof l[1].text, "FRAME %.1f  FPS %.1f  MAX %.0f", (double)m[PERF_FRAME],
             (double)(m[PERF_FRAME] > 0.0f ? 1000.0f / m[PERF_FRAME] : 0.0f), (double)g_max_shown);
    snprintf(l[2].text, sizeof l[2].text, "LOGIC %.1f  WORLD %.1f", (double)m[PERF_LOGIC], (double)m[PERF_WORLD]);
    snprintf(l[3].text, sizeof l[3].text, " CULL %.1f CHAIN %.1f CLIP %.1f", (double)m[PERF_CULL], (double)m[PERF_CHAIN], (double)m[PERF_CLIP]);
    snprintf(l[4].text, sizeof l[4].text, " PROPS %.1f OTHER %.1f", (double)m[PERF_PROPS], (double)other);
    snprintf(l[5].text, sizeof l[5].text, " WAIT VU %.1f DMA %.1f END %.1f", (double)m[PERF_WAIT_VU], (double)m[PERF_WAIT_DMA], (double)m[PERF_WAIT_END]);
    snprintf(l[6].text, sizeof l[6].text, "TRACE %.1f(%.1f) PLYR %.1f GUN %.1f", (double)m[PERF_TRACE], (double)m[PERF_IN_WAIT], (double)m[PERF_PLAYERS],
             (double)m[PERF_GUN]);
    snprintf(l[7].text, sizeof l[7].text, "HUD %.1f SEND %.1f VSYNC %.1f", (double)m[PERF_HUD], (double)m[PERF_GS_SEND], (double)m[PERF_VSYNC]);
    snprintf(l[8].text, sizeof l[8].text, "B %u T %u LIM %u/%uK LEFT %u", batches, tris, limit, tri_limit / 1000u, left);
    {
        const float per_ms = (float)EE_HZ / 1000.0f;   /* the counts went in as cycles */
        const float nt = m[PERF_NTRACE] * per_ms, ns = m[PERF_NSEEK] * per_ms;
        snprintf(l[9].text, sizeof l[9].text, "CLIP XFORM %.1f TRI %.1f", (double)m[PERF_CLIP_X], (double)m[PERF_CLIP_T]);
        snprintf(l[10].text, sizeof l[10].text, "LINES %.0f PLYRS %.0f %.0f US", (double)nt, (double)ns, (double)(nt > 0.5f ? m[PERF_TRACE] * 1000.0f / nt : 0.0f));
        {
            const float per_line = nt > 0.5f ? 1.0f / nt : 0.0f;
            snprintf(l[11].text, sizeof l[11].text, "PER LINE ND %.0f LB %.0f BR %.0f TR %.0f", (double)(m[PERF_CN0] * per_ms * per_line), (double)(m[PERF_CN1] * per_ms * per_line),
                     (double)(m[PERF_CN2] * per_ms * per_line), (double)(m[PERF_CN3] * per_ms * per_line));
        }
    }
    for (int i = 0; i < 12; i++) {
        l[i].x = 24;
        l[i].y = 56 + 18 * i;
        l[i].scale = 2;
        l[i].rgba = GS_SETREG_RGBAQ(0xE0, 0xE0, 0xE0, 0x80, 0);
    }
    overlay_table(gs, 16, 50, 496, 56 + 18 * 12 + 2, l, 12);
}
