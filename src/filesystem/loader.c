/* SPDX-License-Identifier: GPL-3.0-only */
#include "filesystem/loader.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <kernel.h>

#include "filesystem/fs.h"

extern void *_gp;

#define QUEUE 8u
#define PIECE (32u * 1024u)    /* other file reads wait for one piece at most */
#define LOADER_PRIORITY 0x58   /* below the network, above the game loop: it sleeps while the drive works */
#define GAME_PRIORITY 0x60     /* as net_udp.c sets it */

static LoadJob *g_queue[QUEUE];
static volatile unsigned g_head, g_tail;
static int g_wake = -1;
static uint8_t g_stack[16 * 1024] __attribute__((aligned(16)));

static void read_job(LoadJob *j)
{
    int ok = 0;
    long size = 0;
    const int fd = j->cancel ? -1 : open(j->path, O_RDONLY);
    if (fd >= 0) {
        size = (long)lseek(fd, 0, SEEK_END);
        if (size >= 0 && (unsigned long)size <= j->cap && lseek(fd, 0, SEEK_SET) == 0) {
            long got = 0;
            while (got < size && !j->cancel) {
                const long left = size - got;
                const int n = (int)read(fd, j->buf + got, left > (long)PIECE ? PIECE : (size_t)left);
                if (n <= 0) break;
                got += n;
            }
            ok = got == size && !j->cancel;
        }
        close(fd);
    }
    j->size = size;
    __asm__ volatile("" ::: "memory");
    j->state = ok ? LOAD_DONE : LOAD_FAILED;
}

static void loader_thread(void *arg)
{
    (void)arg;
    for (;;) {
        WaitSema(g_wake);
        if (g_tail == g_head) continue;
        read_job(g_queue[g_tail % QUEUE]);
        g_tail++;
    }
}

void loader_start(void)
{
    ee_sema_t s;
    memset(&s, 0, sizeof s);
    s.max_count = QUEUE;
    const int wake = CreateSema(&s);
    if (wake < 0) return;
    g_wake = wake;
    ee_thread_t t;
    memset(&t, 0, sizeof t);
    t.func = (void *)loader_thread;
    t.stack = g_stack;
    t.stack_size = sizeof g_stack;
    t.gp_reg = &_gp;
    t.initial_priority = LOADER_PRIORITY;
    ChangeThreadPriority(GetThreadId(), GAME_PRIORITY);   /* or the reader would only run while the game loop slept */
    const int id = CreateThread(&t);
    if (id < 0 || StartThread(id, NULL) < 0) {
        printf("loader: no thread, files are read as they are asked for\n");
        DeleteSema(g_wake);
        g_wake = -1;
    }
}

void loader_read(LoadJob *job, const char *rel, uint8_t *buf, uint32_t cap)
{
    snprintf(job->path, sizeof job->path, "%s%s", fs_root(), rel);
    job->buf = buf;
    job->cap = cap;
    job->size = 0;
    job->cancel = 0;
    job->state = LOAD_BUSY;
    if (g_wake < 0 || g_head - g_tail >= QUEUE) { read_job(job); return; }
    g_queue[g_head % QUEUE] = job;
    __asm__ volatile("" ::: "memory");
    g_head++;
    SignalSema(g_wake);
}
