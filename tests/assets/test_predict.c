/* Prediction against a simulated server running the same movement code behind a network delay: the client must be
 * where the server later says it was, without waiting for it, and must blend a server-side shove in.
 * Usage: test_predict <mp_shipment.pak>   SPDX-License-Identifier: GPL-3.0-only */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sim/predict.h"

#if defined(_MSC_VER)
#define A64 __declspec(align(64))
#else
#define A64 __attribute__((aligned(64)))
#endif
static A64 unsigned char g_pack[4u << 20];

#define CMD_MS 50
#define DELAY_CMDS 3        /* the newest snapshot the client holds is this many commands old */
#define STEPS 80

static float dist(const float *a, const float *b)
{
    const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

static PmCmd input(int step, float yaw, int32_t time)
{
    PmCmd c;
    memset(&c, 0, sizeof c);
    c.forward = (step / 25) % 2 ? 0 : 127;                 /* walk, stop, walk ... */
    c.right = (step / 40) % 2 ? 127 : 0;
    c.jump = step % 33 == 10;
    c.yaw_deg = yaw + (float)step * 2.0f;
    c.server_time = time;
    return c;
}

/* CoD4x movement keys and the view clock (neither needs a map). Returns 0 on failure. */
static int test_input_and_clock(void)
{
    int f = 0, r = 0;
    move_keys(0.0f, 0.5f, &f, &r);
    if (f != 1 || r != 0) return 0;
    move_keys(0.2f, 0.9f, &f, &r);               /* a forward push that leans a little stays straight */
    if (f != 1 || r != 0) return 0;
    move_keys(0.7f, 0.7f, &f, &r);
    if (f != 1 || r != 1) return 0;
    move_keys(0.37f, 0.93f, &f, &r);             /* 21.7 degrees: the diagonal is kept */
    if (r != 1) return 0;
    f = r = 0;
    move_keys(0.37f, 0.93f, &f, &r);             /* but would not be taken up there */
    if (r != 0) return 0;
    move_keys(-1.0f, 0.0f, &f, &r);
    if (f != 0 || r != -1) return 0;
    move_keys(0.05f, 0.1f, &f, &r);
    if (f != 0 || r != 0) return 0;

    ViewClock c;
    memset(&c, 0, sizeof c);
    uint32_t local = 5000;
    int32_t server = 700000, last = 0, worst = 0;
    for (int frame = 0, snap = 0; frame < 1200; frame++) {
        local += 16;
        /* a snapshot every 50 ms of server time, arriving up to 30 ms late */
        while (server + snap * 50 + (snap * 37 % 31) <= 700000 + (int32_t)(local - 5000)) {
            clock_snapshot(&c, server + snap * 50, 50, local);
            snap++;
        }
        const int32_t t = clock_time(&c, local);
        if (frame > 200) {
            if (t <= last) return 0;             /* never backwards, never standing still */
            const int32_t off = (t - last) - 16;
            if (off > worst) worst = off;
            if (-off > worst) worst = -off;
        }
        last = t;
    }
    if (worst > CLOCK_STEP * 2) return 0;
    clock_snapshot(&c, 100, 50, local);          /* a new level: taken at once */
    return clock_time(&c, local) == 50;
}

int main(int argc, char **argv)
{
    if (!test_input_and_clock()) { printf("RESULT: FAIL (input or clock)\n"); return 1; }
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    size_t n = fread(g_pack, 1, sizeof g_pack, f);
    fclose(f);
    Pak pak; Clp clp; const char *err;
    if (!pak_open(&pak, g_pack, n, &err) || !clp_load(&clp, &pak, &err)) { printf("FAIL load %s\n", err); return 1; }

    float worst = 0.0f, worst_stale = 0.0f, worst_correction = 0.0f, worst_step = 0.0f;
    unsigned runs = 0;
    for (uint32_t s = 0; s < clp.n_spawns; s++) {
        float o[3] = { clp.spawns[s].origin[0], clp.spawns[s].origin[1], clp.spawns[s].origin[2] + 1.0f };
        static PmState history[STEPS + 1];
        PmState server;
        pm_stand_init(&server, o, 1000);
        history[0] = server;
        Predictor p;
        predict_reset(&p);
        for (int i = 1; i <= STEPS; i++) {
            const PmCmd c = input(i, (float)(s % 8) * 45.0f, 1000 + i * CMD_MS);
            pm_stand_run(&clp, &server, &c);                 /* what the server will answer for this command */
            history[i] = server;
            predict_sent(&p, &c);
            PmState out;
            const PmState *known = &history[i > DELAY_CMDS ? i - DELAY_CMDS : 0];
            predict_run(&p, &clp, known, &c, &out);
            const float e = dist(out.origin, server.origin), stale = dist(known->origin, server.origin);
            if (e > worst) worst = e;
            if (stale > worst_stale) worst_stale = stale;
            if (p.correction > worst_correction) worst_correction = p.correction;
        }
        runs++;
    }
    printf("predict: %u runs, worst error %.4f in (snapshot alone would be %.1f in), worst correction %.4f in\n", runs, worst, worst_stale, worst_correction);

    /* a shove the client could not know about: blended in over PREDICT_SMOOTH_MS, no frame jumps by the whole amount */
    {
        float o[3] = { clp.spawns[0].origin[0], clp.spawns[0].origin[1], clp.spawns[0].origin[2] + 1.0f };
        PmState server;
        pm_stand_init(&server, o, 1000);
        PmCmd still;
        memset(&still, 0, sizeof still);
        for (still.server_time = 1050; still.server_time <= 2000; still.server_time += 50) pm_stand_run(&clp, &server, &still);
        Predictor p;
        predict_reset(&p);
        PmState out, prev;
        still.server_time = server.command_time;
        predict_run(&p, &clp, &server, &still, &out);
        PmState shoved = server;
        shoved.origin[2] += 30.0f;                           /* upwards: always free of walls */
        shoved.command_time += 50;
        prev = out;
        for (int i = 1; i <= 10; i++) {
            still.server_time = server.command_time + i * 16;
            PmState base = shoved;
            predict_run(&p, &clp, still.server_time < shoved.command_time ? &server : &base, &still, &out);
            if (i > 3) { const float d = dist(out.origin, prev.origin); if (d > worst_step) worst_step = d; }
            prev = out;
        }
        printf("predict: 30 in shove, largest single frame step %.1f in, error left %.3f\n", worst_step, fabsf(p.error[2]));
        if (!(worst_step < 20.0f && fabsf(p.error[2]) < 0.01f)) { printf("RESULT: FAIL (smoothing)\n"); return 1; }
    }
    {   /* a server that has stopped taking commands: no guessing */
        float o[3] = { clp.spawns[0].origin[0], clp.spawns[0].origin[1], clp.spawns[0].origin[2] + 1.0f };
        PmState server, out;
        pm_stand_init(&server, o, 1000);
        Predictor p;
        predict_reset(&p);
        const PmCmd c = input(0, 0.0f, 1000 + 20000);
        predict_run(&p, &clp, &server, &c, &out);
        if (dist(out.origin, server.origin) != 0.0f || out.command_time != server.command_time) { printf("RESULT: FAIL (stall)\n"); return 1; }
    }
    if (!(worst < 0.01f && worst_correction < 0.01f && worst_stale > 5.0f)) { printf("RESULT: FAIL\n"); return 1; }
    printf("RESULT: PASS\n");
    return 0;
}
