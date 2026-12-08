/* See aes128.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/aes128.h"

#include <string.h>

static uint8_t sbox[256];
static int ready;

static uint8_t twice(uint8_t x) { return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1b)); }
static uint8_t rotl(uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); }

/* The substitution box from its definition: the inverse in GF(2^8), then the affine map. */
static void make_sbox(void)
{
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ twice(p));   /* p walks the field by powers of 3, q by its inverse */
        q ^= (uint8_t)(q << 1);
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        sbox[p] = (uint8_t)(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    ready = 1;
}

void aes128_init(Aes128 *a, const uint8_t key[16])
{
    if (!ready) make_sbox();
    uint8_t *k = a->round_key;
    memcpy(k, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, k + i - 4, 4);
        if (i % 16 == 0) {
            const uint8_t first = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[first];
            rcon = twice(rcon);
        }
        for (int j = 0; j < 4; j++) k[i + j] = (uint8_t)(k[i - 16 + j] ^ t[j]);
    }
}

void aes128_encrypt(const Aes128 *a, uint8_t s[16])
{
    for (int i = 0; i < 16; i++) s[i] ^= a->round_key[i];
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = sbox[s[(i + 4 * (i % 4)) % 16]];   /* substitute and shift the rows */
        if (round < 10)
            for (int c = 0; c < 16; c += 4) {   /* mix each column */
                const uint8_t all = (uint8_t)(t[c] ^ t[c + 1] ^ t[c + 2] ^ t[c + 3]), first = t[c];
                for (int j = 0; j < 4; j++) {
                    const uint8_t next = j == 3 ? first : t[c + j + 1];
                    s[c + j] = (uint8_t)(t[c + j] ^ all ^ twice((uint8_t)(t[c + j] ^ next)));
                }
            }
        else memcpy(s, t, 16);
        for (int i = 0; i < 16; i++) s[i] ^= a->round_key[16 * round + i];
    }
}
