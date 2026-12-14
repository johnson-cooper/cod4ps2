/* SPDX-License-Identifier: GPL-3.0-only */
#include "debug/shot.h"
#include "debug/bench.h"

#include <screenshot.h>
#include <stdio.h>
#include <stdlib.h>

#include "filesystem/fs.h"

#define SHOT_MAX 48u
#define SHOT_SETTLE 8u   /* frames drawn at a pose before it is saved */

static float g_pose[SHOT_MAX][5];
static unsigned g_n, g_at, g_frames;

void shot_init(Arena *scratch)
{
    const size_t mark = arena_mark(scratch);
    void *data = NULL;
#ifdef COD4PS2_DEV   /* development harness: cod4ps2/view.txt */
    const long len = fs_read_file("cod4ps2/view.txt", scratch, &data);
#else
    const long len = -1;
#endif
    const char *s = len > 0 ? (const char *)data : NULL;
    while (s && *s && g_n < SHOT_MAX) {
        float *p = g_pose[g_n];
        char *end = (char *)s;
        int k = 0;
        for (; k < 5; k++) {
            const char *from = end;
            p[k] = (float)strtod(from, &end);
            if (end == from) break;
        }
        if (k == 5) g_n++;
        for (s = end; *s && *s != '\n'; s++) {}
        if (*s) s++;
    }
    arena_reset_to(scratch, mark);
    if (g_n) printf("shot: %u poses to capture\n", g_n);
}

int shot_active(void) { return g_at < g_n; }

void shot_camera(Camera *c)
{
    const float *p = g_pose[g_at];
    c->x = p[0] * 0.0254f;
    c->y = p[2] * 0.0254f;
    c->z = p[1] * 0.0254f;
    c->yaw = 1.5707963f - p[3] * 0.017453292f;
    c->pitch = -p[4] * 0.017453292f;
#ifdef COD4PS2_DEV
    bench_turn(&c->yaw, &c->pitch);
#endif
}

void shot_after_flip(GSGLOBAL *gs)
{
    if (g_at >= g_n || (!bench_replay_end() && ++g_frames < SHOT_SETTLE)) return;
    char path[160];
    snprintf(path, sizeof path, "%scod4ps2/shot%02u.tga", fs_root(), g_at);
    /* the buffer just shown is the one that is no longer being drawn into */
    const unsigned fb = gs->ScreenBuffer[(gs->ActiveBuffer ^ 1) & 1];
    const int ok = ps2_screenshot_file(path, fb / 256u, gs->Width, gs->Height, gs->PSM);
    printf("shot: %u of %u %s\n", g_at + 1u, g_n, ok < 0 ? "FAILED" : "saved");
    g_at++;
    g_frames = 0;
}
