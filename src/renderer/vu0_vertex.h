/* CoD4PS2 - one vertex on VU0 (macro mode), shared by the player bodies and the first-person weapon: two integer positions are
 * blended, transformed into the view, divided by depth and turned into the screen position, the GS fixed-point x/y, the depth integer
 * and s/t/q. About 20 vector operations. The VU rounds toward zero, so results differ from the FPU's in the last bits.
 *
 * Constants (nine quadwords, vu0_load_consts):
 *   vf1 screen centre x, y, depth offset, 0     vf2 focal x, -focal y, 0, 0     vf3 0, 0, depth scale (times 1/z), 0
 *   vf4..vf6 the matrix columns (of the integer position), vf7 the translation
 *   vf10 the blend factor in x                  vf20 zero
 * A caller with a matrix per part reloads vf4..vf7 with vu0_load_matrix.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_VU0_VERTEX_H
#define COD4PS2_VU0_VERTEX_H

#include <stdint.h>

/* f[0..3] screen x, y and unrounded depth; i[4..7] x and y times 16 (cut toward zero), depth, view depth as float bits;
 * f[8..11] s, t, q. */
typedef union { float f[12]; int32_t i[12]; uint64_t q[6]; } Vu0Out __attribute__((aligned(16)));

static inline void vu0_load_consts(const float *kc)
{
    __asm__ volatile(
        "lqc2 $vf1, 0(%[kc])\n"
        "lqc2 $vf2, 16(%[kc])\n"
        "lqc2 $vf3, 32(%[kc])\n"
        "lqc2 $vf4, 48(%[kc])\n"
        "lqc2 $vf5, 64(%[kc])\n"
        "lqc2 $vf6, 80(%[kc])\n"
        "lqc2 $vf7, 96(%[kc])\n"
        "lqc2 $vf10, 112(%[kc])\n"
        "lqc2 $vf20, 128(%[kc])\n"
        :
        : [kc] "r"(kc)
        : "memory");
}

static inline void vu0_load_matrix(const float *m)   /* three columns and the translation, 16-byte aligned */
{
    __asm__ volatile(
        "lqc2 $vf4, 0(%[m])\n"
        "lqc2 $vf5, 16(%[m])\n"
        "lqc2 $vf6, 32(%[m])\n"
        "lqc2 $vf7, 48(%[m])\n"
        :
        : [m] "r"(m)
        : "memory");
}

/* a and b: x in the low and y in the second word (lo), z in the low word of hi; all signed 32-bit. vf11 is left holding the view
 * position. */
#define VU0_VERTEX_BODY                       \
    "pcpyld %[qa], %[ahi], %[alo]\n"          \
    "pcpyld %[qb], %[bhi], %[blo]\n"          \
    "qmtc2 %[qa], $vf8\n"                     \
    "qmtc2 %[qb], $vf9\n"                     \
    "vitof0.xyzw $vf8, $vf8\n"                \
    "vitof0.xyzw $vf9, $vf9\n"                \
    "vsub.xyz $vf9, $vf9, $vf8\n"             \
    "vmulaw.xyz $ACC, $vf8, $vf0\n"           \
    "vmaddx.xyz $vf8, $vf9, $vf10\n"          \
    "vmulaw.xyzw $ACC, $vf7, $vf0\n"          \
    "vmaddax.xyzw $ACC, $vf4, $vf8\n"         \
    "vmadday.xyzw $ACC, $vf5, $vf8\n"         \
    "vmaddz.xyzw $vf11, $vf6, $vf8\n"         \
    "vdiv $Q, $vf0w, $vf11z\n"                \
    "vwaitq\n"                                \
    "vmulq.xyzw $vf12, $vf11, $Q\n"           \
    "vmulq.xyzw $vf18, $vf19, $Q\n"           \
    "vmulaw.xyzw $ACC, $vf1, $vf0\n"          \
    "vmaddaq.xyzw $ACC, $vf3, $Q\n"           \
    "vmadd.xyzw $vf14, $vf12, $vf2\n"         \
    "vftoi4.xy $vf17, $vf14\n"                \
    "vftoi0.z $vf17, $vf14\n"                 \
    "vaddz.w $vf17, $vf20, $vf11\n"           \
    "sqc2 $vf14, 0(%[out])\n"                 \
    "sqc2 $vf17, 16(%[out])\n"                \
    "sqc2 $vf18, 32(%[out])\n"

/* uvq: (u, v, 1, 0) in memory. */
static inline void vu0_vertex(uint64_t alo, uint64_t ahi, uint64_t blo, uint64_t bhi, const float *uvq, Vu0Out *out)
{
    uint64_t qa, qb;
    __asm__ volatile(
        "lqc2 $vf19, 0(%[uv])\n"
        VU0_VERTEX_BODY
        : [qa] "=&r"(qa), [qb] "=&r"(qb)
        : [alo] "r"(alo), [ahi] "r"(ahi), [blo] "r"(blo), [bhi] "r"(bhi), [uv] "r"(uvq), [out] "r"(out)
        : "memory");
}

/* The same with u and v as float bits in the two words of uv; the view position is stored to `view` (16-byte aligned). */
static inline void vu0_vertex_view(uint64_t alo, uint64_t ahi, uint64_t blo, uint64_t bhi, uint64_t uv, Vu0Out *out, float *view)
{
    uint64_t qa, qb, qt;
    __asm__ volatile(
        "pcpyld %[qt], %[one], %[uv]\n"
        "qmtc2 %[qt], $vf19\n"
        VU0_VERTEX_BODY
        "sqc2 $vf11, 0(%[view])\n"
        : [qa] "=&r"(qa), [qb] "=&r"(qb), [qt] "=&r"(qt)
        : [alo] "r"(alo), [ahi] "r"(ahi), [blo] "r"(blo), [bhi] "r"(bhi), [uv] "r"(uv), [one] "r"((uint64_t)0x3f800000u),
          [out] "r"(out), [view] "r"(view)
        : "memory");
}

#endif
