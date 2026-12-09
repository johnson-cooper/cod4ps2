/* The strips of every batch of a render pack must hold exactly the triangles of its list, with the same winding, in runs that
 * stand alone; blended order must be kept. SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "renderer/rms.h"
#include "renderer/strip.h"

static uint64_t key(uint16_t a, uint16_t b, uint16_t c)   /* a triangle whatever corner it starts at; winding kept */
{
    uint64_t k = (uint64_t)a << 32 | (uint64_t)b << 16 | c, l = (uint64_t)b << 32 | (uint64_t)c << 16 | a,
             m = (uint64_t)c << 32 | (uint64_t)a << 16 | b;
    if (l < k) k = l;
    return m < k ? m : k;
}

static int cmp(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    static uint16_t vert[65536];
    static uint8_t flag[65536];
    static uint64_t want[16384], got[16384];
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) { printf("RESULT: FAIL (no pack)\n"); return 1; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)size + 64);
    uint8_t *at = buf + (64 - (uintptr_t)buf % 64) % 64;
    if (fread(at, 1, (size_t)size, f) != (size_t)size) { printf("RESULT: FAIL (short read)\n"); return 1; }
    fclose(f);
    Pak pak;
    Rms r;
    const char *err = "";
    if (!pak_open(&pak, at, (size_t)size, &err) || !rms_load(&r, &pak, &err)) { printf("RESULT: FAIL (%s)\n", err); return 1; }
    unsigned bad = 0, tris = 0, verts = 0;
    for (uint32_t b = 0; b < r.n_batches; b++) {
        const uint16_t *ix = r.indices + r.batches[b].first_index;
        const unsigned nt = r.batches[b].n_indices / 3;
        if (nt > 16384) { bad++; continue; }
        for (int keep = 0; keep < 2; keep++) {
            const unsigned n = strip_build(ix, nt, keep, NULL, NULL);
            if (n > 65536 || n % 4 || strip_build(ix, nt, keep, vert, flag) != n) { bad++; continue; }
            unsigned m = 0;
            for (unsigned i = 0; i < n; i++) {
                if (flag[i] == STRIP_SKIP) continue;
                if (i % STRIP_RUN < 2 || m >= 16384) { bad++; break; }   /* its three corners must lie in one run */
                got[m++] = flag[i] == STRIP_EVEN ? key(vert[i - 2], vert[i - 1], vert[i]) : key(vert[i - 1], vert[i - 2], vert[i]);
            }
            for (unsigned t = 0; t < nt; t++) want[t] = key(ix[3 * t], ix[3 * t + 1], ix[3 * t + 2]);
            if (!keep) { qsort(want, nt, 8, cmp); qsort(got, m, 8, cmp); tris += nt; verts += n; }
            if (m != nt || memcmp(want, got, 8u * nt)) bad++;
        }
    }
    printf("strips: %u batches, %u triangles, %u strip vertices (%.2f a triangle, a list has 3.00), %u bad\n", (unsigned)r.n_batches, tris, verts,
           tris ? (double)verts / tris : 0.0, bad);
    printf("RESULT: %s\n", bad ? "FAIL" : "PASS");
    return bad != 0;
}
