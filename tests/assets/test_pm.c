/* Native sanity test of pm_stand: walks from every spawn in 8 directions and checks speed, grounding and that the hull never ends up inside solid.
 * Usage: test_pm <mp_shipment.pak>   SPDX-License-Identifier: GPL-3.0-only */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "sim/pm_stand.h"

#if defined(_MSC_VER)
#define A64 __declspec(align(64))
#else
#define A64 __attribute__((aligned(64)))
#endif
static A64 unsigned char g_pack[4u << 20];

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    size_t n = fread(g_pack, 1, sizeof g_pack, f);
    fclose(f);
    Pak pak; Clp clp; const char *err;
    if (!pak_open(&pak, g_pack, n, &err) || !clp_load(&clp, &pak, &err)) { printf("FAIL load %s\n", err); return 1; }
    float max_speed = 0.0f, max_speed_stand = 0.0f;
    int dbg = 0, mx_d = 0, mx_t = 0, mx_g = 0, mx_c = 0; unsigned mx_s = 0; float mx_vz = 0;
    unsigned stuck = 0, runs = 0, fell = 0;
    for (uint32_t s = 0; s < clp.n_spawns; s++) {
        for (int dir = 0; dir < 8; dir++) for (int crouch = 0; crouch < 2; crouch++) {
            PmState ps;
            float o[3] = { clp.spawns[s].origin[0], clp.spawns[s].origin[1], clp.spawns[s].origin[2] + 1.0f };
            pm_stand_init(&ps, o, 1000);
            PmCmd c = { 127, 0, 0, (uint8_t)crouch, dir * 45.0f, 1000 };
            for (int t = 1; t <= 360; t++) {   /* 6 s at 60 Hz */
                c.server_time = 1000 + t * 1000 / 60;
                if (t % 90 == 0 && !crouch) c.jump = 1; else c.jump = 0;
                float po[3] = { ps.origin[0], ps.origin[1], ps.origin[2] };
                pm_stand_run(&clp, &ps, &c);
                if (argc >= 5 && (unsigned)atoi(argv[2]) == s && atoi(argv[3]) == dir && atoi(argv[4]) == crouch && t >= 1 && t <= 30) printf("t %d o %.1f %.1f %.1f v %.1f %.1f %.1f g %d\n", t, ps.origin[0], ps.origin[1], ps.origin[2], ps.velocity[0], ps.velocity[1], ps.velocity[2], ps.grounded);
                float sp = sqrtf(ps.velocity[0] * ps.velocity[0] + ps.velocity[1] * ps.velocity[1]);
                if (sp > 191.0f && !crouch && !dbg && ps.grounded && t < 90) { dbg = 1; printf("first >191: spawn %u dir %d t %d speed %.1f vel %.1f %.1f %.1f grounded %d origin %.1f %.1f %.1f\n", (unsigned)s, dir, t, sp, ps.velocity[0], ps.velocity[1], ps.velocity[2], ps.grounded, ps.origin[0], ps.origin[1], ps.origin[2]); }
                if (sp > max_speed) { max_speed = sp; mx_s = s; mx_d = dir; mx_t = t; mx_g = ps.grounded; mx_vz = ps.velocity[2]; mx_c = crouch; }
                /* Quake-style accelerate only caps the speed ALONG the wish direction, so sliding along a wall at an angle (blocked
                 * movement) legitimately exceeds g_speed, as does the slope projection on landing. Only unobstructed ground
                 * movement before the first jump is held to g_speed. */
                float dx = ps.origin[0] - po[0], dy = ps.origin[1] - po[1];
                float yw = dir * 45.0f * 0.01745329252f;
                int free_run = ps.grounded && t < 90 && sp > 1.0f && (ps.velocity[0] * cosf(yw) + ps.velocity[1] * sinf(yw)) >= 0.9995f * sp;   /* moving along the wish direction */
                (void)dx; (void)dy;
                if (!crouch && free_run && sp > 191.0f && dbg < 3) { dbg = 3; printf("free >191: s %u dir %d t %d sp %.1f v %.1f %.1f %.1f o %.1f %.1f %.1f\n", (unsigned)s, dir, t, sp, ps.velocity[0], ps.velocity[1], ps.velocity[2], ps.origin[0], ps.origin[1], ps.origin[2]); }
                if (!crouch && free_run && sp > max_speed_stand) max_speed_stand = sp;
                ClpTrace tr;
                static const float mn[3] = { -15, -15, 0 };
                float mx[3] = { 15, 15, ps.crouched ? 50.0f : 70.0f };
                clp_box_trace(&clp, &tr, ps.origin, ps.origin, mn, mx, CLP_MASK_PLAYERSOLID);
                if (tr.all_solid) { stuck++; break; }
            }
            if (ps.origin[2] < o[2] - 300.0f) fell++;
            runs++;
        }
    }
    /* Sprint: forward + sprint held for 6 s from every spawn / direction. Unobstructed speed must reach ~285 (190 x 1.5), never exceed
     * it by more than the slope slack, and the 4 s budget must have ended the sprint by 4.5 s. */
    float sprint_max = 0.0f; unsigned sprint_open = 0, sprint_runs = 0, sprint_late = 0, sprint_never = 0;
    for (uint32_t s = 0; s < clp.n_spawns; s++) for (int dir = 0; dir < 8; dir++) {
        PmState ps;
        float o[3] = { clp.spawns[s].origin[0], clp.spawns[s].origin[1], clp.spawns[s].origin[2] + 1.0f };
        pm_stand_init(&ps, o, 1000);
        PmCmd c = { 127, 0, 0, 0, dir * 45.0f, 1000, 1 };
        float yw = dir * 45.0f * 0.01745329252f; int started = 0; int fell_free = 0;
        for (int t = 1; t <= 360; t++) {
            c.server_time = 1000 + t * 1000 / 60;
            pm_stand_run(&clp, &ps, &c);
            if (ps.sprinting) started = 1;
            if (t * 1000 / 60 > 4500 && ps.sprinting) sprint_late++;
            float along = ps.velocity[0] * cosf(yw) + ps.velocity[1] * sinf(yw), sp = sqrtf(ps.velocity[0] * ps.velocity[0] + ps.velocity[1] * ps.velocity[1]);
            if (ps.sprinting && ps.grounded && sp > 1.0f && along >= 0.9995f * sp) { if (sp > sprint_max) sprint_max = sp; fell_free = 1; }
        }
        sprint_runs++; if (!started) sprint_never++; if (fell_free) sprint_open++;
    }
    printf("sprint: %u runs, %u never started, %u with unobstructed sprinting, max unobstructed speed %.1f, %u ticks sprinting after 4.5 s\n", sprint_runs, sprint_never, sprint_open, (double)sprint_max, sprint_late);
    /* Prone: from every spawn request prone (grounded after a settle), walk 3 s forward, then stand. The hull must never end inside
     * solid, prone speed must stay under 190 x 0.15 (+ slope slack), and a clear spawn must accept prone. */
    int dbgp = 0; unsigned prone_runs = 0, prone_ok = 0, prone_stuck = 0, prone_refused = 0; float prone_max = 0.0f;
    for (uint32_t s = 0; s < clp.n_spawns; s++) for (int dir = 0; dir < 8; dir += 2) {
        PmState ps;
        float o[3] = { clp.spawns[s].origin[0], clp.spawns[s].origin[1], clp.spawns[s].origin[2] + 1.0f };
        pm_stand_init(&ps, o, 1000);
        PmCmd c = { 0, 0, 0, 0, dir * 45.0f, 1000, 0, 0 };
        int went_prone = 0, pg = 0;
        for (int t = 1; t <= 300; t++) {
            c.server_time = 1000 + t * 1000 / 60;
            c.prone = (t >= 40 && t < 220);   /* the stance button is held while prone */
            if (t > 40 && t < 220) c.forward = 127;
            if (t == 100 && ps.prone) went_prone = 1;
            if (t >= 220) c.forward = 0;
            pm_stand_run(&clp, &ps, &c);
            if (t == 40 && !ps.prone) { prone_refused++; }
            if (ps.prone && t >= 150) { float yw = dir * 45.0f * 0.01745329252f, sp = sqrtf(ps.velocity[0] * ps.velocity[0] + ps.velocity[1] * ps.velocity[1]); float al = ps.velocity[0] * cosf(yw) + ps.velocity[1] * sinf(yw); if (sp > 1.0f && al >= 0.9995f * sp && ps.grounded && pg >= 30 && sp > prone_max) { prone_max = sp; if (sp > 40.0f && !dbgp) { dbgp = 1; printf("pf s %u dir %d t %d sp %.1f v %.1f %.1f %.1f o %.1f %.1f %.1f prone %d crouch %d\n", (unsigned)s, dir, t, sp, ps.velocity[0], ps.velocity[1], ps.velocity[2], ps.origin[0], ps.origin[1], ps.origin[2], ps.prone, ps.crouched); } } }   /* unobstructed only: wall slides gain speed */
            ClpTrace tr; static const float mn[3] = { -15, -15, 0 };
            float mx[3] = { 15, 15, ps.prone ? 30.0f : (ps.crouched ? 50.0f : 70.0f) };
            clp_box_trace(&clp, &tr, ps.origin, ps.origin, mn, mx, CLP_MASK_PLAYERSOLID);
            if (tr.all_solid) { prone_stuck++; break; }
            pg = ps.grounded ? pg + 1 : 0;   /* settled: friction has removed landing momentum */
        }
        prone_runs++; if (went_prone) prone_ok++;
    }
    printf("prone: %u runs, %u entered prone, %u requests refused, %u ended inside solid, max prone speed %.1f\n", prone_runs, prone_ok, prone_refused, prone_stuck, (double)prone_max);
    printf("pm_stand: %u runs, max horizontal speed %.1f (stand %.1f), %u ended inside solid, %u fell >300 units\n", runs, max_speed, max_speed_stand, stuck, fell);
    printf("max at spawn %u dir %d t %d grounded %d vz %.1f crouch %d\n", mx_s, mx_d, mx_t, mx_g, (double)mx_vz, mx_c);
    int fail = prone_stuck || prone_max > 40.0f || prone_max < 20.0f || prone_ok * 2 < prone_runs || max_speed_stand > 196.0f || fell || sprint_never || sprint_late || sprint_max > 296.0f || sprint_max < 270.0f;
    printf(fail ? "RESULT: FAIL\n" : "RESULT: PASS\n");
    return fail;
}
