/* CoD4PS2 - AES-128 encryption of one block (FIPS-197), for the wrapping CoD4x expects around uploaded player stats.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_AES128_H
#define COD4PS2_AES128_H

#include <stdint.h>

typedef struct { uint8_t round_key[176]; } Aes128;

void aes128_init(Aes128 *a, const uint8_t key[16]);
void aes128_encrypt(const Aes128 *a, uint8_t block[16]);

#endif
