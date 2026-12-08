/* SPDX-License-Identifier: GPL-3.0-only */
#include "core/crc32.h"

static uint32_t g_table[256];
static int g_ready;

static void init_table(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_table[i] = c;
    }
    g_ready = 1;
}

uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    if (!g_ready)
        init_table();
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (len--)
        crc = g_table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}
