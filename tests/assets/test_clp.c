/* Native (desktop) test of the portable C loaders against the real converter output.
 * Usage: test_clp <mp_shipment.pak> <mp_shipment.points> [mp_shipment.traces]
 * SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "collision/clp.h"

#if defined(_MSC_VER)
#define A64 __declspec(align(64))
#else
#define A64 __attribute__((aligned(64)))
#endif
static A64 uint8_t g_pack[4u << 20];
static A64 uint8_t g_copy[4u << 20];
static A64 uint8_t g_gold[2u << 20];
static A64 uint8_t g_traces[2u << 20];

static float rdf(const uint8_t *b) { float f; memcpy(&f, b, 4); return f; }
static uint32_t rdu(const uint8_t *b) { uint32_t u; memcpy(&u, b, 4); return u; }

static size_t slurp(const char *path, uint8_t *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(2); }
    size_t n = fread(buf, 1, cap, f);
    fclose(f);
    return n;
}

/* Compares clp_box_trace with oracle traces (sim::cm box_trace, world model). strict: every answer must be bit-exact;
 * otherwise C may only be more open than the oracle, never less. */
static int check_traces(const Clp *clp_, const char *path, int strict)
{
    const Clp clp = *clp_;
    {
        size_t tsz = slurp(path, g_traces, sizeof g_traces);
        if (tsz < 8 || memcmp(g_traces, "GTR1", 4) != 0 || tsz != 8u + (size_t)rdu(g_traces + 4) * 76u) { printf("FAIL bad traces file\n"); return 1; }
        uint32_t n = rdu(g_traces + 4), exact = 0, open_c = 0, bad = 0, oracle_hit = 0;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *r = g_traces + 8 + (size_t)i * 76;
            float v[12];
            for (int k = 0; k < 12; k++) v[k] = rdf(r + k * 4);
            int32_t mask = (int32_t)rdu(r + 48);
            float wf = rdf(r + 52), wn[3] = { rdf(r + 56), rdf(r + 60), rdf(r + 64) };
            uint32_t wflags = rdu(r + 68);
            ClpTrace t;
            clp_box_trace(&clp, &t, v, v + 3, v + 6, v + 9, mask);
            uint32_t gflags = (uint32_t)t.start_solid | ((uint32_t)t.all_solid << 1) | ((uint32_t)t.walkable << 2);
            if (wf < 1.0f || (wflags & 1)) oracle_hit++;
            int same = t.fraction == wf && gflags == wflags && t.normal[0] == wn[0] && t.normal[1] == wn[1] && t.normal[2] == wn[2];
            if (same) { exact++; continue; }
            /* The C port has no terrain triangles, so it may only be MORE open than the oracle (later or no hit). */
            int more_open = !strict && t.fraction > wf || ((wflags & 3) && !(gflags & 3));
            if (more_open) { open_c++; continue; }
            if (bad < 5) printf("trace #%u: C fraction %.6f flags %u normal (%g %g %g) vs oracle %.6f flags %u (%g %g %g), start (%g %g %g) end (%g %g %g)\n", (unsigned)i, t.fraction, (unsigned)gflags, t.normal[0], t.normal[1], t.normal[2], wf, (unsigned)wflags, wn[0], wn[1], wn[2], v[0], v[1], v[2], v[3], v[4], v[5]);
            bad++;
        }
        printf("%s traces: %u cases, %u hit in oracle, %u exact, %u only open in C (C more open than oracle), %u wrong\n", strict ? "strict" : "lenient", (unsigned)n, (unsigned)oracle_hit, (unsigned)exact, (unsigned)open_c, (unsigned)bad);
        return bad != 0;
    }

}

int main(int argc, char **argv)
{
    if (argc < 3) { printf("usage: test_clp pak points\n"); return 2; }
    int fails = 0;
    size_t psz = slurp(argv[1], g_pack, sizeof g_pack), gsz = slurp(argv[2], g_gold, sizeof g_gold);

    Pak pak; Clp clp; const char *err = NULL;
    if (!pak_open(&pak, g_pack, psz, &err)) { printf("FAIL pak_open: %s\n", err); return 1; }
    if (!clp_load(&clp, &pak, &err)) { printf("FAIL clp_load: %s\n", err); return 1; }
    printf("loaded: %u entries, %u planes, %u brushes, %u nodes, %u spawns, %u unresolved plane refs\n",
           (unsigned)pak.count, (unsigned)clp.n_planes, (unsigned)clp.n_brushes, (unsigned)clp.n_nodes,
           (unsigned)clp.n_spawns, (unsigned)clp.unresolved_planes);

    ClpGolden g;
    if (!clp_golden_check(&clp, g_gold, (uint32_t)gsz, &g, &err)) { printf("FAIL golden: %s\n", err); return 1; }
    printf("golden: %u points, %u nonzero in oracle, %u mismatches\n", (unsigned)g.points, (unsigned)g.nonzero, (unsigned)g.mismatches);
    if (g.mismatches) {
        printf("FAIL first mismatch #%u at (%g %g %g): want %d got %d\n", (unsigned)g.first_bad, g.first_bad_p[0],
               g.first_bad_p[1], g.first_bad_p[2], (int)g.first_bad_want, (int)g.first_bad_got);
        fails++;
    }

    if (argc >= 4) fails += check_traces(&clp, argv[3], 1);

    /* Corruption: flip every 61st byte of the pack (and the first 600) in turn; pak_open must reject each one that
     * lands on meaningful bytes. Padding bytes may legitimately pass, so count them separately. */
    unsigned rejected = 0, accepted = 0;
    for (size_t i = 0; i < psz; i = (i < 600 ? i + 1 : i + 61)) {
        memcpy(g_copy, g_pack, psz);
        g_copy[i] ^= 0x5A;
        Pak q;
        if (pak_open(&q, g_copy, psz, &err)) accepted++; else rejected++;
    }
    printf("corruption: %u rejected, %u accepted (accepted must be alignment padding only)\n", rejected, accepted);
    /* Verify the accepted ones are padding: an accepted flip must not change any entry byte. */
    for (size_t i = 0; i < psz; i = (i < 600 ? i + 1 : i + 61)) {
        memcpy(g_copy, g_pack, psz);
        g_copy[i] ^= 0x5A;
        Pak q;
        if (pak_open(&q, g_copy, psz, &err)) {
            for (uint32_t e = 0; e < pak.count; e++) {
                const PakEntry *pe = &pak.entries[e];
                if (i >= pe->offset && i < (size_t)pe->offset + pe->stored_size) { printf("FAIL flip at %zu inside entry accepted\n", i); fails++; }
            }
            if (i < 32u + pak.count * 32u + pak.strings_size) { printf("FAIL flip at %zu inside header/table accepted\n", i); fails++; }
        }
    }
    /* Truncation / garbage */
    if (pak_open(&pak, g_pack, psz - 1, &err)) { printf("FAIL truncated pack accepted\n"); fails++; }
    if (pak_open(&pak, g_gold, gsz, &err)) { printf("FAIL non-pack accepted\n"); fails++; }

    printf(fails ? "RESULT: FAIL (%d)\n" : "RESULT: PASS\n", fails);
    return fails != 0;
}
