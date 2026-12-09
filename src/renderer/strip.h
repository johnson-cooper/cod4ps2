/* CoD4PS2 - turns a batch's triangle list into triangle strips for the VU1 strip program. Portable C: also tested on the
 * desktop. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_STRIP_H
#define COD4PS2_STRIP_H

#include <stdint.h>

#define STRIP_RUN 72u        /* vertices a VU1 run takes */
#define STRIP_SKIP 0u        /* the vertex ends no triangle (the first two of a strip, padding) */
#define STRIP_EVEN 1u        /* ends a triangle wound as the list had it, taken in strip order */
#define STRIP_ODD 2u         /* ends one that is wound the other way round in strip order */

/* Writes the strips of ntri triangles (indices ix) as one vertex sequence: vert[i] is an index from ix, flag[i] says what the
 * vertex ends. Every STRIP_RUN vertices stand alone (a strip crossing the boundary repeats two vertices), and the length is a
 * multiple of four. With keep_order the triangles are drawn in list order, for blended surfaces. vert and flag may both be
 * NULL to only count. Returns the number of vertices. */
unsigned strip_build(const uint16_t *ix, unsigned ntri, int keep_order, uint16_t *vert, uint8_t *flag);

#endif
