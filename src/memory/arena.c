/* SPDX-License-Identifier: GPL-3.0-only */
#include "memory/arena.h"

#include <stdio.h>
#include <kernel.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

/* Left unallocated for the SDK (newlib heap metadata, stdio buffers, RPC buffers, thread stacks). At 4 MiB, 816 KiB
 * of it stayed unused in a running match (PCSX2, 2026-12-07), part of which now holds the USB and MMCE drivers. */
#define HEAP_HEADROOM KIB(3584)

static Arena g_arenas[ARENA_COUNT];
static size_t g_probe;
static size_t g_total;
static unsigned g_frame_flip;

/* Initial split of the block we obtain. These are the first illustrative numbers from the project
 * brief; they get replaced by measured values in docs/MEMORY_BUDGET.md. */
static const struct { const char *name; size_t size; } k_plan[ARENA_COUNT] = {
    [ARENA_PERM]   = { "perm",   KIB(3584) },
    [ARENA_MAP]    = { "map",    KIB(21376) },
    [ARENA_TEX]    = { "tex",    KIB(128) },   /* only the placeholder room textures (48 KiB) use it */
    [ARENA_FRAME0] = { "frame0", KIB(512) },
    [ARENA_FRAME1] = { "frame1", KIB(512) },
};

extern char _end[];

/* Static estimate of EE RAM above the loaded image: total RAM minus the image's end. The stack and
 * SDK allocations live in this span too, which is why HEAP_HEADROOM is held back. (A malloc-size
 * probe was tried first and is unreliable: newlib's sbrk does not check against real RAM.) */
static size_t ram_above_image(void)
{
    size_t total = (size_t)GetMemorySize();
    size_t end = (size_t)(uintptr_t)_end;
    return total > end ? total - end : 0;
}

int mem_boot(void)
{
    g_probe = ram_above_image();

    size_t want = 0;
    for (int i = 0; i < ARENA_COUNT; i++)
        want += (k_plan[i].size + 63u) & ~(size_t)63u;

    if (g_probe < want + HEAP_HEADROOM) {
        printf("mem: RAM above image %u KiB < arenas %u KiB + headroom %u KiB\n", (unsigned)(g_probe / 1024),
               (unsigned)(want / 1024), (unsigned)(HEAP_HEADROOM / 1024));
        return 0;
    }

    uint8_t *block = (uint8_t *)memalign(64, want);
    if (!block) {
        printf("mem: memalign(%u) failed\n", (unsigned)want);
        return 0;
    }
    memset(block, 0, want);

    size_t off = 0;
    for (int i = 0; i < ARENA_COUNT; i++) {
        size_t sz = (k_plan[i].size + 63u) & ~(size_t)63u;
        g_arenas[i] = (Arena){ .name = k_plan[i].name, .base = block + off, .size = sz };
        off += sz;
    }
    g_total = want;
    printf("mem: probe %u KiB, arenas %u KiB, headroom left %u KiB\n", (unsigned)(g_probe / 1024),
           (unsigned)(want / 1024), (unsigned)((g_probe - want) / 1024));
    return 1;
}

Arena *mem_arena(ArenaId id) { return &g_arenas[id]; }

void *arena_alloc(Arena *a, size_t bytes, size_t align)
{
    if (align < 4)
        align = 4;
    size_t start = (a->used + (align - 1)) & ~(align - 1);
    if (start > a->size || bytes > a->size - start) {
        a->fails++;
        return NULL;
    }
    a->used = start + bytes;
    if (a->used > a->peak)
        a->peak = a->used;
    return a->base + start;
}

size_t arena_mark(const Arena *a) { return a->used; }

void arena_reset_to(Arena *a, size_t mark)
{
    if (mark <= a->used)
        a->used = mark;
}

void arena_reset(Arena *a) { a->used = 0; }

size_t mem_heap_probe_bytes(void) { return g_probe; }
size_t mem_arena_total(void) { return g_total; }

size_t mem_arena_used_total(void)
{
    size_t n = 0;
    for (int i = 0; i < ARENA_COUNT; i++)
        n += g_arenas[i].used;
    return n;
}

size_t mem_arena_peak_total(void)
{
    size_t n = 0;
    for (int i = 0; i < ARENA_COUNT; i++)
        n += g_arenas[i].peak;
    return n;
}

Arena *mem_frame_begin(void)
{
    g_frame_flip ^= 1u;
    Arena *a = &g_arenas[ARENA_FRAME0 + g_frame_flip];
    arena_reset(a);
    return a;
}
