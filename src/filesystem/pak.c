/* SPDX-License-Identifier: GPL-3.0-only */
#include "filesystem/pak.h"

#include <string.h>

#include "core/crc32.h"

#define HEADER_SIZE 32u
#define ENTRY_SIZE 32u

_Static_assert(sizeof(PakEntry) == ENTRY_SIZE, "PakEntry must be 32 bytes");

static uint32_t rd32(const uint8_t *b, size_t off)
{
    return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) | ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
}

static const char *entry_name(const Pak *p, const PakEntry *e)
{
    return p->strings + e->name_off;
}

int pak_open(Pak *p, const void *data, size_t size, const char **err)
{
    const char *dummy;
    if (!err)
        err = &dummy;
    memset(p, 0, sizeof *p);
    const uint8_t *b = (const uint8_t *)data;

    if (!b || ((uintptr_t)b & 3u)) { *err = "buffer null or not 4-byte aligned"; return 0; }
    if (size < HEADER_SIZE || size > 0x7FFFFFFFu) { *err = "size out of range"; return 0; }
    if (memcmp(b, "C4PK", 4) != 0) { *err = "bad magic"; return 0; }
    if (rd32(b, 4) != 1u) { *err = "unsupported version"; return 0; }
    uint32_t count = rd32(b, 8);
    uint32_t table_off = rd32(b, 12), strings_off = rd32(b, 16), strings_size = rd32(b, 20), file_size = rd32(b, 24);
    uint32_t meta_crc = rd32(b, 28);

    if (file_size != size) { *err = "file size mismatch"; return 0; }
    if (count > PAK_MAX_ENTRIES) { *err = "too many entries"; return 0; }
    uint32_t table_end = table_off + count * ENTRY_SIZE;   /* count <= 4096: cannot overflow */
    if (table_off != HEADER_SIZE || strings_off != table_end) { *err = "bad table/strings layout"; return 0; }
    if (strings_size > size || strings_off > size - strings_size) { *err = "strings out of bounds"; return 0; }
    uint32_t strings_end = strings_off + strings_size;

    uint32_t crc = crc32_update(0, b, 28);
    crc = crc32_update(crc, b + HEADER_SIZE, strings_end - HEADER_SIZE);
    if (crc != meta_crc) { *err = "header/table/strings checksum mismatch"; return 0; }

    p->base = b;
    p->size = (uint32_t)size;
    p->count = count;
    p->entries = (const PakEntry *)(const void *)(b + table_off);   /* 4-aligned: table_off == 32 */
    p->strings = (const char *)(b + strings_off);
    p->strings_size = strings_size;

    for (uint32_t i = 0; i < count; i++) {
        const PakEntry *e = &p->entries[i];
        if (e->name_off >= strings_size || !memchr(p->strings + e->name_off, 0, strings_size - e->name_off)) {
            *err = "entry name out of range"; return 0;
        }
        if (e->flags != 0 || e->stored_size != e->raw_size) { *err = "compression not supported"; return 0; }
        if (e->align == 0 || (e->align & (e->align - 1)) != 0 || (e->offset % e->align) != 0) { *err = "entry misaligned"; return 0; }
        if (e->offset < strings_end || e->stored_size > size || e->offset > size - e->stored_size) { *err = "entry out of bounds"; return 0; }
        if (crc32_update(0, b + e->offset, e->stored_size) != e->crc) { *err = "entry checksum mismatch"; return 0; }
        for (uint32_t j = 0; j < i; j++) {
            const PakEntry *q = &p->entries[j];
            if (strcmp(entry_name(p, e), entry_name(p, q)) == 0) { *err = "duplicate entry name"; return 0; }
            if (e->stored_size && q->stored_size && e->offset < q->offset + q->stored_size &&
                q->offset < e->offset + e->stored_size) { *err = "entries overlap"; return 0; }
        }
    }
    return 1;
}

const void *pak_find(const Pak *p, const char *name, uint32_t *size)
{
    for (uint32_t i = 0; i < p->count; i++) {
        const PakEntry *e = &p->entries[i];
        if (strcmp(entry_name(p, e), name) == 0) {
            if (size)
                *size = e->stored_size;
            return p->base + e->offset;
        }
    }
    return NULL;
}
