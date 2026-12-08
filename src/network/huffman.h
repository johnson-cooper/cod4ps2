/* CoD4PS2 - the static Huffman code of CoD4's network messages, built from the 256 byte frequencies that the game's own
 * executable holds (cod4ps2-convert netfreq writes them to netfreq.tbl; nothing of the table is part of this source).
 * Portable C99, no allocation (tests/network/test_cod4x.c).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_HUFFMAN_H
#define COD4PS2_HUFFMAN_H

#include <stdint.h>

#define HUFF_TABLE_BYTES 1024u   /* netfreq.tbl: 256 little-endian 32-bit frequencies */
#define HUFF_MAX_BITS 11u        /* the longest code the game's table gives */

typedef struct {
    uint16_t code[256];                  /* first bit sent in bit 0 */
    uint8_t len[256];
    uint16_t look[1u << HUFF_MAX_BITS];  /* next bits -> symbol | length << 9; 0: no such code */
} Huff;

/* Builds the code. Returns 0 if the table is unusable (a zero frequency, or a code longer than HUFF_MAX_BITS). */
int huff_build(Huff *h, const uint8_t table[HUFF_TABLE_BYTES]);

/* Returns the number of bytes written to out, or 0 if they do not fit. */
uint32_t huff_encode(const Huff *h, const uint8_t *in, uint32_t n, uint8_t *out, uint32_t cap);

/* The next byte of `in` (nbytes long) from bit *at, which it advances. Returns -1 at the end or on a bad code. The
 * padding bits of the last byte may decode to extra bytes: the caller stops at its own end marker. */
int huff_next(const Huff *h, const uint8_t *in, uint32_t nbytes, uint32_t *at);

#endif
