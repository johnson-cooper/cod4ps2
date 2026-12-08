/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/progress.h"

#include <string.h>

static ProgRank g_rank[PROG_RANKS];
static unsigned g_ranks;
static ProgItem g_item[PROG_ITEMS];
static unsigned g_items;
static struct { const char *ref; uint8_t n, rank; } g_attach[PROG_ATTACH];
static unsigned g_attaches;
static struct { const char *name; uint8_t rank; } g_feature[4];
static unsigned g_features;
static ProgCamo g_camo[PROG_CAMOS];
static unsigned g_camos;
static const char *g_camo_name[CAMO_COUNT];

static uint32_t number(const char *s)
{
    uint32_t v = 0;
    for (; *s >= '0' && *s <= '9' && v < 100000000u; s++) v = v * 10u + (uint32_t)(*s - '0');
    return v;
}

void prog_load(char *text, size_t len)
{
    g_ranks = g_items = g_attaches = g_features = g_camos = 0;
    for (int k = 0; k < CAMO_COUNT; k++) g_camo_name[k] = NULL;
    size_t i = 0;
    while (text && i < len) {
        char *f[10];
        unsigned n = 0;
        f[n++] = text + i;
        while (i < len && text[i] != '\n') {
            if (text[i] == '|' && n < 10u) { text[i] = 0; f[n++] = text + i + 1; }
            else if (text[i] == '\r') text[i] = 0;
            i++;
        }
        if (i >= len) break;          /* a line that is not ended is not whole */
        text[i++] = 0;
        const char kind = f[0][0];
        if (kind == 'R' && n >= 7 && g_ranks < PROG_RANKS && number(f[1]) == g_ranks) {
            ProgRank *r = &g_rank[g_ranks++];
            r->lo = number(f[2]); r->hi = number(f[3]); r->icon = f[4]; r->short_name = f[5]; r->name = f[6];
        } else if ((kind == 'W' || kind == 'G' || kind == 'K') && g_items < PROG_ITEMS) {
            ProgItem *it = &g_item[g_items];
            memset(it, 0, sizeof *it);
            it->kind = kind;
            it->about = it->preview = "";
            if (kind == 'W' && n >= 9) {          /* W|id|slot|ref|rank|bits|preview|name|about */
                it->slot = f[2][0]; it->ref = f[3]; it->unlock = (uint8_t)number(f[4]); it->attach = (uint8_t)number(f[5]);
                it->preview = f[6]; it->name = f[7]; it->about = f[8];
            } else if (kind == 'G' && n >= 5) {   /* G|id|ref|rank|name */
                it->slot = 'G'; it->ref = f[2]; it->unlock = (uint8_t)number(f[3]); it->name = f[4];
            } else if (kind == 'K' && n >= 7) {   /* K|id|slot|ref|rank|name|about */
                it->slot = f[2][0]; it->ref = f[3]; it->unlock = (uint8_t)number(f[4]); it->name = f[5]; it->about = f[6];
            } else continue;
            it->id = (uint16_t)number(f[1]);
            g_items++;
        } else if (kind == 'A' && n >= 4 && g_attaches < PROG_ATTACH) {
            g_attach[g_attaches].ref = f[1]; g_attach[g_attaches].n = (uint8_t)number(f[2]); g_attach[g_attaches++].rank = (uint8_t)number(f[3]);
        } else if (kind == 'M' && n >= 3 && number(f[1]) < CAMO_COUNT) {
            g_camo_name[number(f[1])] = f[2];
        } else if (kind == 'C' && n >= 9 && g_camos < PROG_CAMOS) {
            ProgCamo *c = &g_camo[g_camos++];
            c->ref = f[1]; c->tier = (uint8_t)number(f[2]); c->stat = (uint16_t)number(f[3]); c->rank = (uint8_t)number(f[4]);
            c->digital = (uint16_t)number(f[5]); c->blue = (uint16_t)number(f[6]); c->red = (uint16_t)number(f[7]); c->gold = number(f[8]) != 0;
        } else if (kind == 'F' && n >= 3 && g_features < 4u) {
            g_feature[g_features].name = f[1]; g_feature[g_features++].rank = (uint8_t)number(f[2]);
        }
    }
}

int prog_loaded(void) { return g_ranks != 0; }
unsigned prog_items(void) { return g_items; }
const ProgItem *prog_item_at(unsigned i) { return i < g_items ? &g_item[i] : NULL; }
unsigned prog_ranks(void) { return g_ranks; }

unsigned prog_rank_of(int32_t xp)
{
    unsigned r = 0;
    while (r + 1u < g_ranks && xp >= 0 && (uint32_t)xp >= g_rank[r + 1u].lo) r++;
    return r;
}

const ProgRank *prog_rank(unsigned rank) { return rank < g_ranks ? &g_rank[rank] : NULL; }

const ProgItem *prog_item(char kind, unsigned id)
{
    for (unsigned i = 0; i < g_items; i++)
        if (g_item[i].kind == kind && g_item[i].id == id) return &g_item[i];
    return NULL;
}

const ProgItem *prog_item_by_ref(const char *ref, size_t len)
{
    for (unsigned i = 0; i < g_items; i++)
        if (strlen(g_item[i].ref) == len && memcmp(g_item[i].ref, ref, len) == 0) return &g_item[i];
    return NULL;
}

const ProgCamo *prog_camo(const char *ref, size_t len)
{
    for (unsigned i = 0; i < g_camos; i++)
        if (strlen(g_camo[i].ref) == len && memcmp(g_camo[i].ref, ref, len) == 0) return &g_camo[i];
    return NULL;
}

const char *prog_camo_name(int camo) { return camo > 0 && camo < CAMO_COUNT && g_camo_name[camo] ? g_camo_name[camo] : "None"; }

unsigned prog_camo_headshots(const ProgCamo *c, int camo)
{
    return !c ? 0u : camo == 3 ? c->digital : camo == 4 ? c->red : camo == 5 ? c->blue : 0u;
}

int prog_camo_open(const ProgCamo *c, int camo, unsigned rank, int32_t (*stat)(const void *ctx, int index), const void *ctx)
{
    if (camo == 0) return 1;
    if (!c || camo < 0 || camo >= CAMO_COUNT) return 0;
    if (camo <= 2) return rank >= c->rank;
    if (camo < 6) return stat(ctx, c->stat) >= (int32_t)prog_camo_headshots(c, camo);
    if (!c->gold) return 0;
    for (unsigned i = 0; i < g_camos; i++)
        if (g_camo[i].tier == c->tier && stat(ctx, g_camo[i].stat) < (int32_t)g_camo[i].red) return 0;
    return 1;
}

unsigned prog_attach_rank(const char *weapon_ref, int n)
{
    for (unsigned i = 0; i < g_attaches; i++)
        if (g_attach[i].n == n && strcmp(g_attach[i].ref, weapon_ref) == 0) return g_attach[i].rank;
    return 0;
}

unsigned prog_feature_rank(const char *name)
{
    for (unsigned i = 0; i < g_features; i++)
        if (strcmp(g_feature[i].name, name) == 0) return g_feature[i].rank;
    return 0;
}
