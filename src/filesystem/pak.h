/* CoD4PS2 - C4PK pack reader. Format: docs/ASSET_FORMAT.md; writer + reference validator: tools/asset_converter/src/pak.rs.
 *
 * pak_open() performs every check the Rust reader does (magic, version, layout, entry bounds/alignment/overlap/duplicates,
 * header+table+strings CRC, per-entry CRC) before returning, and never reads outside [data, data+size). The buffer must stay
 * alive and 4-byte aligned (arena_alloc'd 64-byte aligned buffers satisfy this).
 * Portable C: also compiled natively for the desktop tests.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PAK_H
#define COD4PS2_PAK_H

#include <stddef.h>
#include <stdint.h>

#define PAK_MAX_ENTRIES 4096u

typedef struct {
    uint32_t kind, flags, name_off, offset, stored_size, raw_size, align, crc;
} PakEntry;   /* on-disk layout, 32 bytes, little-endian (the EE is little-endian) */

typedef struct {
    const uint8_t *base;
    uint32_t size;
    uint32_t count;
    const PakEntry *entries;
    const char *strings;
    uint32_t strings_size;
} Pak;

/* Returns 1 on success. On failure returns 0 and sets *err to a static message. */
int pak_open(Pak *p, const void *data, size_t size, const char **err);

/* Entry data by name; NULL if absent. Sets *size (if non-NULL). */
const void *pak_find(const Pak *p, const char *name, uint32_t *size);

#endif
