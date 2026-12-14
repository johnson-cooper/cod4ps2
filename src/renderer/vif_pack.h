/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PS2_VIF_PACK_H
#define PS2_VIF_PACK_H

#include <stdint.h>

/* Five TTE tags. The caller reserves 80 bytes at a 16-byte aligned
 * destination. ITOP counts strip vertices or list triangles, while
 * all three UNPACKs count vertices (4..72, padded to a multiple of 4).
 * Keep two ordered doubleword stores per tag, including on UCAB. */
static inline void vif_pack_run(volatile uint64_t *dst, uint32_t t, uint32_t nv,
                                uint32_t pos, uint32_t uv, uint32_t col)
{
    /* Put NUM in its final lane once. Both four-byte streams also
     * share the REF opcode and quadword count. */
    const uint64_t num = (uint64_t)nv << 48;
    /* Recover QWC from that lane with a single 64-bit shift. Starting
     * from nv instead costs extra zero extensions on the EE. */
    const uint64_t ref4 = UINT64_C(0x30000000) | (num >> (48 + 2));
    const uint64_t ref8 = UINT64_C(0x30000000) | (num >> (48 + 1));

    dst[0] = UINT64_C(0x10000000);                         /* CNT */
    dst[1] = UINT64_C(0x0400000001000101) | ((uint64_t)t << 32); /* STCYCL + ITOP */
    dst[2] = ((uint64_t)(pos & 0x0fffffffu) << 32) | ref8;
    dst[3] = UINT64_C(0x6d00c00000000000) | num;           /* V4_16 unsigned, TOPS+0 */
    dst[4] = ((uint64_t)(uv & 0x0fffffffu) << 32) | ref4;
    dst[5] = UINT64_C(0x6500804800000000) | num;           /* V2_16 signed, TOPS+72 */
    dst[6] = ((uint64_t)(col & 0x0fffffffu) << 32) | ref4;
    dst[7] = UINT64_C(0x6e00c09000000000) | num;           /* V4_8 unsigned, TOPS+144 */
    dst[8] = UINT64_C(0x10000000);                         /* CNT */
    dst[9] = UINT64_C(0x14000000);                         /* MSCAL 0 + NOP */
}

#endif
