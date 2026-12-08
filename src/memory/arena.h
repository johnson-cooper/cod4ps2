/* CoD4PS2 - fixed-size memory arenas with high-water-mark tracking.
 *
 * All gameplay memory comes from arenas carved once at boot out of one EE heap block (see mem_boot).
 * There is no malloc/free in the frame loop. An arena is a bump allocator with explicit mark/reset;
 * a failed allocation is counted and returns NULL (never aborts), so callers must degrade gracefully.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_ARENA_H
#define COD4PS2_ARENA_H

#include "core/common.h"

typedef struct Arena {
    const char *name;
    uint8_t *base;
    size_t size;
    size_t used;
    size_t peak;      /* high-water mark of 'used' since boot */
    uint32_t fails;   /* allocations refused for lack of space */
} Arena;

typedef enum {
    ARENA_PERM,    /* boot to power-off */
    ARENA_MAP,     /* per-map; reset on map change */
    ARENA_TEX,     /* texture staging / EE-side texture copies */
    ARENA_FRAME0,  /* per-frame scratch, double-buffered */
    ARENA_FRAME1,
    ARENA_COUNT
} ArenaId;

/* Finds the largest free EE heap block (binary search, boot only), reserves 'headroom' bytes
 * of it for SDK/IOP-RPC/stack use and carves the arenas from the rest. Returns 0 on failure. */
int mem_boot(void);

Arena *mem_arena(ArenaId id);
void *arena_alloc(Arena *a, size_t bytes, size_t align);
size_t arena_mark(const Arena *a);
void arena_reset_to(Arena *a, size_t mark);
void arena_reset(Arena *a);

/* Boot-time heap facts for the debug overlay and docs/MEMORY_BUDGET.md. */
size_t mem_heap_probe_bytes(void);   /* largest contiguous malloc that succeeded at boot */
size_t mem_arena_total(void);        /* sum of arena sizes */
size_t mem_arena_used_total(void);
size_t mem_arena_peak_total(void);

/* Per-frame scratch arena for the frame being built; flips and clears the other one. */
Arena *mem_frame_begin(void);

#endif
