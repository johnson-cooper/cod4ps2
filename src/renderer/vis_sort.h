/* World and prop ordering, shared with the native regression tests. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_VIS_SORT_H
#define COD4PS2_VIS_SORT_H

#include <stdint.h>
#include <string.h>

typedef struct { float key; uint16_t batch; uint8_t cls; uint8_t sk; } Vis;   /* cls: 0 opaque, 1 alpha-tested, 2 blended; sk: material sort key */

/* Three stable passes by batch then material sort key. Result lives in tmp. */
static void sort_layers(Vis *v, Vis *tmp, unsigned n)
{
    for (unsigned pass = 0; pass < 3; pass++) {
        Vis *src = (pass & 1u) ? tmp : v, *dst = (pass & 1u) ? v : tmp;
        unsigned at[256] = { 0 }, sum = 0;
        for (unsigned i = 0; i < n; i++) at[pass < 2 ? (src[i].batch >> (8u * pass)) & 255u : src[i].sk]++;
        for (unsigned d = 0; d < 256u; d++) { const unsigned c = at[d]; at[d] = sum; sum += c; }
        for (unsigned i = 0; i < n; i++) dst[at[pass < 2 ? (src[i].batch >> (8u * pass)) & 255u : src[i].sk]++] = src[i];
    }
}

/* Nearest first. The keys are positive floats, so their top 16 bits order them to better than 1 %; two counting passes over those
 * are several times faster than qsort for the thousands of batches a large map has in view. */
static void sort_by_key(Vis *v, Vis *tmp, unsigned n)
{
    for (unsigned shift = 16; shift < 32; shift += 8) {
        unsigned at[256] = { 0 }, sum = 0;
        /* The digit is one byte of the key (both targets are little-endian). Reading it directly avoids the four byte loads
         * and stores that GCC emits on the EE for a memcpy of the key, in both loops. */
        const unsigned byte = shift >> 3;
        for (unsigned i = 0; i < n; i++) at[((const uint8_t *)&v[i].key)[byte]]++;
        for (unsigned d = 0; d < 256u; d++) {
            const unsigned c = at[d];
            at[d] = sum;
            sum += c;
        }
        for (unsigned i = 0; i < n; i++) tmp[at[((const uint8_t *)&v[i].key)[byte]]++] = v[i];
        /* Two stable passes, so the result is back in the original array. */
        Vis *swap = v;
        v = tmp;
        tmp = swap;
    }
}

#endif
