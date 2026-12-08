/* CRC-32 (zip polynomial 0xEDB88320), the checksum C4PK packs use.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_CRC32_H
#define COD4PS2_CRC32_H
#include <stddef.h>
#include <stdint.h>

/* Continue a running CRC: pass 0 to start. crc32_update(crc32_update(0,a,n),b,m) == crc32 of a||b. */
uint32_t crc32_update(uint32_t crc, const void *data, size_t len);
#endif
