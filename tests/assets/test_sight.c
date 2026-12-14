/* Native test of the sight lines (clp_sight_blocked): on many random segments of a map, with and without the hint of
 * the last blocker, the answer must be that of the whole trace. Also prints how much work each way does.
 * Usage: test_sight <mp_map.pak> [segments]
 * Build: cl /std:c11 /O2 /fp:strict /Isrc tests\assets\test_sight.c src\collision\clp.c src\collision\clp_trace.c src\filesystem\pak.c src\core\crc32.c
 * SPDX-License-Identifier: GPL-3.0-only */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "collision/clp_trace.h"

#if defined(_MSC_VER)
#define A64 __declspec(align(64))
#else
#define A64 __attribute__((aligned(64)))
#endif
static A64 unsigned char g_pack[24u << 20];

static uint32_t g_seed = 12345u;
static float rnd(float lo, float hi)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * (float)(g_seed >> 8) * (1.0f / 16777215.0f);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    const size_t n = fread(g_pack, 1, sizeof g_pack, f);
    fclose(f);
    Pak pak; Clp clp; const char *err;
    if (!pak_open(&pak, g_pack, n, &err) || !clp_load(&clp, &pak, &err) || !clp.n_spawns) { printf("FAIL load %s\n", err); return 1; }
    const unsigned total = argc > 2 ? (unsigned)atoi(argv[2]) : 2000000u;
    static const float zero[3] = { 0.0f, 0.0f, 0.0f };
    static uint32_t hint[1024];
    static ClpSight sight;
    for (unsigned i = 0; i < 1024u; i++) hint[i] = CLP_NO_HINT;
    unsigned bad = 0, blocked = 0, unclear = 0, solid = 0, crowded = 0, most = 0;
    uint64_t full[4] = { 0 }, any[4] = { 0 };
    unsigned walked = 0;
    float start[3] = { 0 }, base[3] = { 0 };
    for (unsigned i = 0; i < total; i++) {
        /* an eye near a spawn (now and then anywhere, also inside walls), lines in groups of 64 from about the same place */
        if (i % 64u == 0u) {
            const ClpSpawn *s = &clp.spawns[(unsigned)rnd(0.0f, (float)clp.n_spawns - 0.5f) % clp.n_spawns];
            const float spread = i % 640u ? 200.0f : 1500.0f;
            base[0] = s->origin[0] + rnd(-spread, spread);
            base[1] = s->origin[1] + rnd(-spread, spread);
            base[2] = s->origin[2] + rnd(-40.0f, 200.0f);
        }
        for (int a = 0; a < 3; a++) start[a] = base[a] + rnd(-2.0f, 2.0f);
        const unsigned slot = i % 1024u;
        const float reach = i % 3u == 0u ? 100.0f : 1500.0f;
        float end[3] = { start[0] + rnd(-reach, reach), start[1] + rnd(-reach, reach), start[2] + rnd(-150.0f, 150.0f) };
        if (i % 97u == 0u) end[0] = start[0], end[1] = start[1];   /* axis lines */
        ClpTrace t;
        uint32_t s0[4];
        for (int k = 0; k < 4; k++) s0[k] = clp_stat[k];
        clp_trace_init(&t);
        clp_box_trace(&clp, &t, start, end, zero, zero, 1);
        const int want = t.fraction < 1.0f && !t.start_solid;
        for (int k = 0; k < 4; k++) full[k] += clp_stat[k] - s0[k];
        const int clear = clp_sight_clear(&clp, &sight, start, 1);
        unclear += !clear;
        crowded += sight.n > CLP_SIGHT_NEAR;
        if (sight.n <= CLP_SIGHT_NEAR && sight.n > most) most = sight.n;
        solid += t.start_solid;
        for (int k = 0; k < 4; k++) s0[k] = clp_stat[k];
        const int got = clp_sight_blocked(&clp, start, end, 1, clear, NULL, NULL);
        for (int k = 0; k < 4; k++) any[k] += clp_stat[k] - s0[k];
        const int hinted = clp_sight_blocked(&clp, start, end, 1, clear, &hint[slot], &walked);
        blocked += want;
        if (got != want || hinted != want) {
            if (bad++ < 10u)
                printf("differs: %u start %g %g %g end %g %g %g want %d any-hit %d hinted %d (fraction %g solid %d clear %d)\n", i, start[0],
                       start[1], start[2], end[0], end[1], end[2], want, got, hinted, t.fraction, t.start_solid, clear);
        }
    }
    printf("sight: %u lines, %u blocked, %u start solid, %u from a start not clear, %u differ, hinted walks %u, %u with too many brushes near (most held %u)\n", total, blocked, solid, unclear, bad, walked, crowded, most);
    printf("work per line (nodes, list nodes, brushes, terrain trees): full %.1f %.1f %.1f %.1f, any-hit %.1f %.1f %.1f %.1f\n",
           (double)full[0] / total, (double)full[1] / total, (double)full[2] / total, (double)full[3] / total,
           (double)any[0] / total, (double)any[1] / total, (double)any[2] / total, (double)any[3] / total);
    return bad != 0u;
}
