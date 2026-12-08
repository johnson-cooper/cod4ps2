/* CoD4PS2 - filesystem abstraction over the PS2 device prefixes.
 *
 * The data root is derived from argv[0] (e.g. "host:", "mass:/cod4ps2/", "cdrom0:\\") so the same ELF
 * works from PCSX2 host filesystem, USB, MMCE, HDD or disc without hardcoded emulator paths.
 * File reads go into caller-supplied arenas; nothing here calls malloc.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_FS_H
#define COD4PS2_FS_H

#include "memory/arena.h"

void fs_init(const char *argv0);
const char *fs_root(void);   /* e.g. "host:" or "mass:/cod4ps2/" */

/* Reads <root><rel> into 'a' (NUL-terminated). Returns the size, or -1 if missing / too big for the arena. */
long fs_read_file(const char *rel, Arena *a, void **out);

/* Last attempt, for the overlay. */
const char *fs_last_status(void);

#endif
