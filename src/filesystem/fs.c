/* SPDX-License-Identifier: GPL-3.0-only */
#include "filesystem/fs.h"

#include <stdio.h>
#include <string.h>

static char g_root[96] = "host:";
static char g_status[64] = "not tried";

void fs_init(const char *argv0)
{
    /* Keep everything up to and including the last path separator of argv[0] (or just "dev:" if none). */
    if (argv0 && argv0[0]) {
        size_t n = strlen(argv0), cut = 0;
        const char *colon = strchr(argv0, ':');
        for (size_t i = 0; i < n; i++)
            if (argv0[i] == '/' || argv0[i] == '\\')
                cut = i + 1;
        if (!cut && colon)
            cut = (size_t)(colon - argv0) + 1;
        if (cut && cut < sizeof g_root) {
            memcpy(g_root, argv0, cut);
            g_root[cut] = 0;
        }
    }
    printf("fs: root '%s'\n", g_root);
}

const char *fs_root(void) { return g_root; }
const char *fs_last_status(void) { return g_status; }

long fs_read_file(const char *rel, Arena *a, void **out)
{
    char path[160];
    snprintf(path, sizeof path, "%s%s", g_root, rel);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(g_status, sizeof g_status, "missing %s", rel);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) {
        fclose(f);
        snprintf(g_status, sizeof g_status, "bad size %s", rel);
        return -1;
    }
    uint8_t *buf = (uint8_t *)arena_alloc(a, (size_t)size + 1, 64);
    if (!buf) {
        fclose(f);
        snprintf(g_status, sizeof g_status, "arena full %s", rel);
        return -1;
    }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size) {
        snprintf(g_status, sizeof g_status, "short read %s", rel);
        return -1;
    }
    buf[size] = 0;
    *out = buf;
    snprintf(g_status, sizeof g_status, "ok %s %ld B", rel, size);
    return size;
}
