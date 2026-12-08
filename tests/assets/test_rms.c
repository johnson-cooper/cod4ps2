/* Native (desktop) test of the render-mesh loader against the real converter output.
 * Usage: test_rms <mp_shipment.rnd> [expected_batches expected_verts expected_tris]
 * SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "renderer/rms.h"

#if defined(_MSC_VER)
#define A64 __declspec(align(64))
#else
#define A64 __attribute__((aligned(64)))
#endif
static A64 uint8_t g_pack[4u << 20];
static A64 uint8_t g_copy[4u << 20];

int main(int argc, char **argv)
{
    if (argc < 2) { printf("usage: test_rms file.rnd [batches verts tris]\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { printf("cannot open %s\n", argv[1]); return 2; }
    size_t psz = fread(g_pack, 1, sizeof g_pack, f);
    fclose(f);

    int fails = 0;
    Pak pak; Rms r; const char *err = NULL;
    if (!pak_open(&pak, g_pack, psz, &err)) { printf("FAIL pak_open: %s\n", err); return 1; }
    if (!rms_load(&r, &pak, &err)) { printf("FAIL rms_load: %s\n", err); return 1; }
    printf("loaded: %u batches, %u verts, %u tris, %u materials, bounds (%g %g %g)..(%g %g %g)\n", (unsigned)r.n_batches,
           (unsigned)r.n_verts, (unsigned)(r.n_indices / 3), (unsigned)r.n_materials, r.mins[0], r.mins[1], r.mins[2], r.maxs[0], r.maxs[1], r.maxs[2]);
    /* The expected counts are for the world; prop model batches follow it. */
    uint32_t world_verts = 0, world_indices = 0;
    for (uint32_t b = 0; b < r.n_world_batches; b++) { world_verts += r.batches[b].n_verts; world_indices += r.batches[b].n_indices; }
    printf("world: %u batches, %u verts, %u tris; props: %u models, %u placed\n", (unsigned)r.n_world_batches, (unsigned)world_verts,
           (unsigned)(world_indices / 3), (unsigned)r.n_props, (unsigned)r.n_inst);
    if (argc >= 5 && (r.n_world_batches != (uint32_t)atoi(argv[2]) || world_verts != (uint32_t)atoi(argv[3]) || world_indices / 3 != (uint32_t)atoi(argv[4]))) {
        printf("FAIL counts differ from the converter's report\n");
        fails++;
    }

    /* Dequantised vertices must lie inside the world bounds (with one quantum of slack). */
    unsigned outside = 0;
    for (uint32_t b = 0; b < r.n_world_batches; b++) {
        const RmsBatch *bt = &r.batches[b];
        for (uint32_t i = 0; i < bt->n_verts; i++) {
            const RmsVert *v = &r.verts[bt->first_vert + i];
            for (int k = 0; k < 3; k++) {
                float x = bt->mins[k] + v->p[k] * (bt->maxs[k] - bt->mins[k]) / 65535.0f;
                if (x < r.mins[k] - 0.01f || x > r.maxs[k] + 0.01f) outside++;
            }
        }
    }
    printf("dequantised coordinates outside world bounds: %u\n", outside);
    if (outside) fails++;

    /* Prop vertices (model space) must lie inside their model's bounding sphere, and every placement must name a model. */
    unsigned loose = 0, bad_inst = 0;
    for (uint32_t p = 0; p < r.n_props; p++) {
        const RmsProp *pr = &r.props[p];
        for (uint32_t b = pr->first_batch; b < pr->first_batch + pr->n_batches; b++) {
            const RmsBatch *bt = &r.batches[b];
            for (uint32_t i = 0; i < bt->n_verts; i++) {
                const RmsVert *v = &r.verts[bt->first_vert + i];
                float d2 = 0.0f;
                for (int k = 0; k < 3; k++) {
                    float x = bt->mins[k] + v->p[k] * (bt->maxs[k] - bt->mins[k]) / 65535.0f - pr->centre[k];
                    d2 += x * x;
                }
                float lim = pr->radius * 1.01f + 0.5f;
                if (d2 > lim * lim) loose++;
            }
        }
    }
    for (uint32_t i = 0; i < r.n_inst; i++) if (r.inst[i].model >= r.n_props) bad_inst++;
    printf("prop vertices outside their sphere: %u, placements without a model: %u\n", loose, bad_inst);
    if (loose || bad_inst) fails++;

    /* Textures: every textured material has an in-range palette + index block and indices use the palette fully or partly. */
    unsigned textured = 0, flagged_missing = 0, flat = 0;
    for (uint32_t m = 0; m < r.n_materials; m++) {
        const uint8_t *pal = rms_tex_palette(&r, m), *px = rms_tex_pixels(&r, m);
        if (!pal != !(r.materials[m].flags & RMS_MF_TEXTURED)) flagged_missing++;
        if (pal) textured++;
        if (px) {   /* the quantiser must use more than one palette entry for any non-flat texture; count flat ones */
            unsigned seen[256] = {0}, used = 0;
            for (uint32_t i = 0; i < (uint32_t)r.materials[m].tex_w * r.materials[m].tex_h; i++) if (!seen[px[i]]++) used++;
            if (used == 1) flat++;
        }
    }
    printf("textured materials: %u of %u (flag/size mismatches: %u, single-colour textures: %u)\n", textured, (unsigned)r.n_materials, flagged_missing, flat);
    if (flagged_missing || textured == 0) fails++;

    /* Structural fields: flip each byte of info/materials/batches/indices in a copy and call rms_load directly (the
     * pack CRC is bypassed on purpose: this tests rms_load's own checks). It must never crash; changes to counts
     * must always be rejected. */
    static const char *secs[] = { "rms/info", "rms/materials", "rms/batches", "rms/indices" };   /* verts and texdata hold no structure */
    unsigned rej = 0, acc = 0, count_acc = 0;
    for (unsigned s = 0; s < 4; s++) {
        uint32_t sz;
        const uint8_t *sec = (const uint8_t *)pak_find(&pak, secs[s], &sz);
        size_t off = (size_t)(sec - g_pack);
        size_t step = s == 3 ? 97 : 1;   /* the index array is large: sample it */
        for (size_t i = 0; i < sz; i += step) {
            memcpy(g_copy, g_pack, psz);
            g_copy[off + i] ^= 0x5A;
            Pak q = pak;
            q.base = g_copy;
            q.entries = (const PakEntry *)(g_copy + ((const uint8_t *)pak.entries - g_pack));
            q.strings = (const char *)(g_copy + ((const uint8_t *)pak.strings - g_pack));
            Rms rr;
            int ok = rms_load(&rr, &q, &err);
            if (ok) { acc++; if (s == 0 && i >= 4 && i < 20) count_acc++; } else rej++;
        }
    }
    printf("structure flips: %u rejected, %u accepted (accepted = harmless fields such as colours, bounds or in-range indices), %u count-field flips accepted\n", rej, acc, count_acc);
    if (count_acc) { printf("FAIL a count change was accepted\n"); fails++; }

    printf("RESULT: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
