/* CoD4PS2 - reading files in the background. A weapon's model and sounds take about a second to come from a USB drive;
 * read on the game loop's thread that second is a frozen picture. One thread reads the queued files in order, a piece at
 * a time, while the game loop goes on. Used for files the game can be without for a moment.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_LOADER_H
#define COD4PS2_LOADER_H

#include <stdint.h>

typedef enum { LOAD_IDLE = 0, LOAD_BUSY, LOAD_DONE, LOAD_FAILED } LoadState;

/* One read. The caller owns it and its buffer, and leaves both alone while the state is LOAD_BUSY. */
typedef struct {
    char path[160];
    uint8_t *buf;            /* 64-byte aligned */
    uint32_t cap;
    long size;               /* of the file, when LOAD_DONE */
    volatile int state;      /* LoadState */
    volatile int cancel;     /* set by the caller: no longer wanted; ends LOAD_FAILED, soon */
} LoadJob;

/* Starts the thread. Without it (or if it failed) reads are done at once, by the caller. */
void loader_start(void);
/* Queues <root><rel> to be read into buf. The job must not be busy. */
void loader_read(LoadJob *job, const char *rel, uint8_t *buf, uint32_t cap);

#endif
