/* See huffman.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/huffman.h"

#include <string.h>

#define LEAVES 257u                  /* 256 bytes and one escape leaf of weight 0, which is never sent */
#define NODES (2u * LEAVES - 1u)

/* Among equal weights the lower byte value goes first, with one exception in the game's table: 205 goes before 155.
 * Both facts were found by comparing the codes with what a server accepts. */
static uint32_t rank_of(uint32_t node)
{
    if (node == 205u) return 2u * 155u - 1u;
    return 2u * node;
}

int huff_build(Huff *h, const uint8_t table[HUFF_TABLE_BYTES])
{
    uint32_t weight[NODES];
    uint16_t parent[NODES];
    uint8_t bit[NODES], used[NODES];
    memset(h, 0, sizeof *h);
    memset(used, 0, sizeof used);
    for (uint32_t i = 0; i < 256u; i++) {
        const uint8_t *p = table + 4u * i;
        weight[i] = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        if (weight[i] == 0u || weight[i] > 0xffffffu) return 0;
    }
    weight[256] = 0;
    for (uint32_t next = LEAVES; next < NODES; next++) {   /* join the two lightest; the first is the 0 branch */
        uint32_t pick[2] = { NODES, NODES };
        for (int k = 0; k < 2; k++) {
            for (uint32_t i = 0; i < next; i++) {
                if (used[i]) continue;
                if (pick[k] == NODES || weight[i] < weight[pick[k]] || (weight[i] == weight[pick[k]] && rank_of(i) < rank_of(pick[k])))
                    pick[k] = i;
            }
            used[pick[k]] = 1;
            parent[pick[k]] = (uint16_t)next;
            bit[pick[k]] = (uint8_t)k;
        }
        weight[next] = weight[pick[0]] + weight[pick[1]];
    }
    for (uint32_t s = 0; s < 256u; s++) {
        uint32_t code = 0, len = 0;
        for (uint32_t n = s; n != NODES - 1u; n = parent[n], len++) code = (code << 1) | bit[n];   /* leaf to root: the root's bit ends lowest */
        if (len == 0u || len > HUFF_MAX_BITS) return 0;
        h->code[s] = (uint16_t)code;
        h->len[s] = (uint8_t)len;
        for (uint32_t i = code; i < (1u << HUFF_MAX_BITS); i += 1u << len) h->look[i] = (uint16_t)(s | len << 9);
    }
    return 1;
}

uint32_t huff_encode(const Huff *h, const uint8_t *in, uint32_t n, uint8_t *out, uint32_t cap)
{
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t len = h->len[in[i]], code = h->code[in[i]];
        if ((at + len + 7u) / 8u > cap) return 0;
        for (uint32_t k = 0; k < len; k++, at++) {
            if ((at & 7u) == 0u) out[at >> 3] = 0;
            out[at >> 3] |= (uint8_t)(((code >> k) & 1u) << (at & 7u));
        }
    }
    return (at + 7u) / 8u;
}

int huff_next(const Huff *h, const uint8_t *in, uint32_t nbytes, uint32_t *at)
{
    const uint32_t end = nbytes * 8u, pos = *at;
    if (pos >= end) return -1;
    uint32_t window = 0;
    for (uint32_t k = pos >> 3, shift = 0; k < nbytes && shift < 24u; k++, shift += 8u) window |= (uint32_t)in[k] << shift;
    const uint16_t e = h->look[(window >> (pos & 7u)) & ((1u << HUFF_MAX_BITS) - 1u)];
    if (!e || pos + (e >> 9) > end) return -1;
    *at = pos + (e >> 9);
    return e & 0x1ff;
}
