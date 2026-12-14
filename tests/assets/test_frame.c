/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include "debug/frame_stats.h"
#include "platform/frame_pace.h"
#include "renderer/vis_sort.h"
#include "renderer/world_clip.h"
#include "renderer/clip_groups.h"

/* Original edge walk for exact comparison, including UVs and winding. */
static int reference_plane(const CV *in, int n, CV *out, int plane, float gx, float gy)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const CV *a = &in[i], *b = &in[(i + 1) % n];
        float da, db;
        switch (plane) {
        case 0: da = a->z - WORLD_NEAR_Z;           db = b->z - WORLD_NEAR_Z;           break;
        case 1: da = gx * a->z - a->x;     db = gx * b->z - b->x;     break;
        case 2: da = gx * a->z + a->x;     db = gx * b->z + b->x;     break;
        case 3: da = gy * a->z - a->y;     db = gy * b->z - b->y;     break;
        default: da = gy * a->z + a->y;    db = gy * b->z + b->y;     break;
        }
        if (da >= 0 && m < WORLD_CLIP_CAP)
            out[m++] = *a;
        if ((da >= 0) != (db >= 0) && m < WORLD_CLIP_CAP) {
            float t = da / (da - db);
            out[m++] = (CV){a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t, a->z + (b->z - a->z) * t,
                            a->u + (b->u - a->u) * t, a->v + (b->v - a->v) * t};
        }
    }
    return m;
}

static float sample_coord(void)
{
    static uint32_t state = 41;
    state = 1664525u * state + 1013904223u;
    return ((int)(state >> 20) - 2048) / 512.0f;
}

/* Independent scalar corner test from the original unfiltered path. */
static unsigned clip_flags(float x, float y, float z, float lx, float ly, float gx, float gy)
{
    unsigned flags = z < WORLD_NEAR_Z ? 1u : 0u;
    if ( x > gx * z) flags |= 2u;
    if (-x > gx * z) flags |= 4u;
    if ( y > gy * z) flags |= 8u;
    if (-y > gy * z) flags |= 16u;
    if (z < WORLD_NEAR_Z * 1.005f || x > lx * z || -x > lx * z || y > ly * z || -y > ly * z)
        flags |= 32u;
    return flags;
}

static void test_clip_groups(void)
{
    const ClipGroup point = {{0,0,0},{0,0,0}};
    const float identity[3][3] = {{1,0,0},{0,1,0},{0,0,1}};
    float at[3] = {0,0,WORLD_NEAR_Z};
    /* On the near plane the VU margin can reject a still-visible triangle. */
    assert(clip_group_needed(&point, identity, at, 4, 3, 1, 1, WORLD_NEAR_Z));
    at[2] = WORLD_NEAR_Z * 1.005f;
    assert(!clip_group_needed(&point, identity, at, 4, 3, 1, 1, WORLD_NEAR_Z));
    ClipGroup edge = {{1,0,1},{8,0,1}};
    at[2] = 0;
    assert(clip_group_needed(&edge, identity, at, 4, 3, 1, 1, WORLD_NEAR_Z));
    edge.lo[0] = 2;
    assert(!clip_group_needed(&edge, identity, at, 4, 3, 1, 1, WORLD_NEAR_Z));
    unsigned skipped = 0, useful = 0;
    for (unsigned trial = 0; trial < 32768; trial++) {
        const float gx = 0.1f + (float)(trial % 20) * 0.1f, gy = gx * 0.75f;
        const float lx = gx * 2.73f, ly = gy * 3.12f;
        float m[3][3], t[3];
        for (int j = 0; j < 3; j++) {
            t[j] = sample_coord();
            for (int k = 0; k < 3; k++) m[j][k] = sample_coord() / 65536.0f;
        }
        ClipGroup g = {{65535,65535,65535},{0,0,0}};
        unsigned candidate = 0;
        for (unsigned tri = 0; tri <= trial % CLIP_GROUP_TRIS; tri++) {
            unsigned any = 0, common = 31;
            for (int i = 0; i < 3; i++) {
                uint16_t p[3];
                for (int j = 0; j < 3; j++)
                    p[j] = (uint16_t)((sample_coord() + 4.0f) * 8192.0f);
                if (trial % 7 == 0) p[i] = UINT16_MAX;
                if (trial % 5 == 0) p[(i + 1) % 3] = 0;
                clip_group_extend(&g, p);
                float a[3];
                for (int j = 0; j < 3; j++)
                    a[j] = t[j] + p[0] * m[j][0] + p[1] * m[j][1] + p[2] * m[j][2];
                const unsigned flags = clip_flags(a[0], a[1], a[2], lx, ly, gx, gy);
                any |= flags;
                common &= flags;
            }
            if ((any & 32u) && !common) candidate = 1;
        }
        int needed = clip_group_needed(&g, m, t, lx, ly, gx, gy, WORLD_NEAR_Z);
        assert(!candidate || needed);
        skipped += !needed;
        useful += candidate;
    }
    assert(skipped && useful);
    printf("clip groups: %u skipped, %u with candidates, zero missed in 32768 trials\n", skipped, useful);
}

static void test_clip(void)
{
    const float gx = 1.25f, gy = 0.9375f;
    for (unsigned trial = 0; trial < 1024; trial++) {
        int count = 3 + (trial & 1);
        CV input[4];
        for (int i = 0; i < count; i++) {
            input[i].x = sample_coord();
            input[i].y = sample_coord();
            input[i].z = sample_coord();
            input[i].u = sample_coord();
            input[i].v = sample_coord();
        }
        if (!(trial % 4)) input[0].z = WORLD_NEAR_Z;
        if (!(trial % 5)) input[1].x = gx * input[1].z;
        if (!(trial % 7)) input[2].y = -gy * input[2].z;
        if (!(trial % 9)) input[2].z = 0.0f;
        for (unsigned mask = 0; mask < 32; mask++) {
            CV a[WORLD_CLIP_CAP], b[WORLD_CLIP_CAP], ref[WORLD_CLIP_CAP], tmp[WORLD_CLIP_CAP];
            memcpy(a, input, count * sizeof(CV));
            memcpy(ref, input, count * sizeof(CV));
            int n = count, want = count;
            CV *got = clip_polygon(a, b, &n, mask, gx, gy);
            for (int plane = 0; plane < 5 && want; plane++) {
                if (!(mask & (1u << plane))) continue;
                want = reference_plane(ref, want, tmp, plane, gx, gy);
                memcpy(ref, tmp, want * sizeof(CV));
            }
            assert(n == want && !memcmp(got, ref, want * sizeof(CV)));
        }
    }
}

static void test_intervals(uint32_t field)
{
    FrameStats s = {0};
    uint32_t t = UINT32_MAX - 40;
    for (unsigned i = 0; i < FRAME_SAMPLES; i++) {
        uint32_t next = t + field * (i < 12 ? 3 : 2);
        frame_record(&s, t, next, field);
        t = next;
    }
    frame_record(&s, 0, 1, field);
    assert(s.n == FRAME_SAMPLES && s.total == (uint64_t)2412 * field);
    assert(s.missed == 12 && s.longest == 12 && s.streak == 0);
    assert(s.fields[1] == 1188 && s.fields[2] == 12);
    frame_sort(&s);
    assert(frame_percentile(&s, 50) == field * 2);
    assert(frame_percentile(&s, 95) == field * 2);
    assert(frame_percentile(&s, 99) == field * 2);
    assert(frame_percentile(&s, 100) == field * 3);
    assert(frame_low(&s, 100, field * 60) == 20);
    assert(frame_low(&s, 1000, field * 60) == 20);
}

static void test_pacing(uint32_t field)
{
    FramePace pace = {0};
    uint32_t now = UINT32_MAX - field / 2u;
    const uint32_t busy = field - field / 16u;
    frame_pace_update(&pace, now, busy, field);
    /* A near-full field still fits. Five long flips in 60 also stay free. */
    for (unsigned i = 0; i < 120; i++) {
        now += i >= 115 ? 2u * field : field;
        frame_pace_update(&pace, now, busy, field);
        assert(!pace.hold);
    }
    /* Recorded burst at offsets 15 and 17..31, then 28 clean flips. */
    for (unsigned i = 0; i < 60; i++) {
        now += (i == 15 || (i >= 17 && i <= 31)) ? 2u * field : field;
        frame_pace_update(&pace, now, busy, field);
        assert(!pace.hold);
    }
    assert(!pace.window && !pace.slow && !pace.calm);
    /* Sweep all possible clean tails after six late flips. A late flip
     * at the boundary holds immediately. A clean tail of 1..14 needs a
     * confirming miss before the full 15 clean flips have elapsed. */
    for (unsigned tail = 0; tail <= 54; tail++) {
        FramePace boundary = pace;
        uint32_t tick = now;
        for (unsigned i = 0; i < 60; i++) {
            tick += i >= 54 - tail && i < 60 - tail ? 2u * field : field;
            frame_pace_update(&boundary, tick, busy, field);
            assert(boundary.hold == (unsigned)(i == 59 && tail == 0));
        }
        assert(!boundary.window && !boundary.slow && !boundary.calm);
        assert(boundary.pending == (tail && tail < 15u ? 15u - tail : 0u));
        if (!tail) continue;
        for (unsigned clean = tail; clean < 16u; clean++) {
            FramePace missed = boundary;
            frame_pace_update(&missed, tick + 2u * field, busy, field);
            assert(missed.hold == (unsigned)(clean < 15u));
            assert(!missed.pending && !missed.calm);
            if (missed.hold) assert(!missed.window && !missed.slow);
            tick += field;
            frame_pace_update(&boundary, tick, busy, field);
            assert(!boundary.hold);
        }
        assert(!boundary.pending);
    }
    /* Recurring late flips still trigger a hold, even with low CPU work.
     * Nine clean flips at the boundary defer entry until the next miss. */
    for (unsigned i = 0; i <= 60; i++) {
        now += i % 10u == 0 ? 2u * field : field;
        frame_pace_update(&pace, now, field / 2u, field);
        if (i == 59) assert(pace.pending == 6u);
        assert(pace.hold == (unsigned)(i == 60));
    }
    for (unsigned i = 0; i < 240; i++) {
        now += 2u * field;
        frame_pace_update(&pace, now, i == 119 ? busy : field / 2u, field);
        assert(pace.hold == (unsigned)(i != 239));
    }
    assert(!pace.window && !pace.slow && !pace.calm);
}

static unsigned key(const Vis *v, int layers)
{
    if (layers) return ((unsigned)v->sk << 16) | v->batch;
    uint32_t k;
    memcpy(&k, &v->key, sizeof k);
    return k >> 16;
}

static void test_sort(unsigned n, int layers)
{
    static Vis a[8193], b[8193], original[8193];
    unsigned char seen[8192] = {0};
    for (unsigned i = 0; i < n; i++) {
        /* Repeated keys with an independent original index for checking stability. */
        a[i].key = layers ? (float)i : (float)((i * 31337u) % 1021u);
        a[i].batch = (uint16_t)(layers ? (i * 53u % 431u) * 149u : i);
        a[i].cls = (uint8_t)(i % 3);
        a[i].sk = (uint8_t)(i % 7);
        original[i] = a[i];
    }
    a[n].key = b[n].key = -1;
    if (layers) sort_layers(a, b, n);
    else sort_by_key(a, b, n);
    const Vis *v = layers ? b : a;
    unsigned prev = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = layers ? (unsigned)v[i].key : v[i].batch;
        assert(j < n && !seen[j] && !memcmp(&original[j], &v[i], sizeof *v));
        seen[j] = 1;
        if (i) {
            unsigned x = key(&v[i-1], layers), y = key(&v[i], layers);
            assert(x < y || (x == y && prev < j));
        }
        prev = j;
    }
    assert(a[n].key == -1 && b[n].key == -1);
}

int main(void)
{
    test_pacing(4920115u);
    test_pacing(5898240u);
    test_clip();
    test_clip_groups();
    test_intervals(4920115u);
    test_intervals(5898240u);
    for (int i = 0; i < 2; i++) {
        test_sort(0, i);
        test_sort(1, i);
        test_sort(1024, i);
        test_sort(8192, i);
    }
    puts("frame statistics, pacing, visibility order and clipping OK");
    return 0;
}
