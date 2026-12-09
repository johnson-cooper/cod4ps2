/* CoD4PS2 - greedy triangle stripifier. Corners are shared only when their vertex index is the same and the triangles keep
 * their winding, so a strip draws exactly the triangles of the list. SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/strip.h"

#include <string.h>

#define WINDOW 192u          /* longer batches are stripped a window at a time */
#define NONE 0xFFu
#define PER_EDGE 3u          /* neighbours remembered across one edge */

static uint8_t g_adj[WINDOW][3][PER_EDGE];   /* triangles holding edge e of a triangle the other way round */
static uint8_t g_used[WINDOW];

typedef struct { uint16_t *vert; uint8_t *flag; unsigned n; } Out;

static void put(Out *o, uint16_t v, uint8_t f)
{
    if (o->vert) { o->vert[o->n] = v; o->flag[o->n] = f; }
    o->n++;
}

#define BUCKETS 512u

static uint32_t edge_key(uint16_t a, uint16_t b) { return (uint32_t)a << 16 | b; }
static unsigned bucket(uint32_t key) { return (key * 0x9E3779B1u) >> 23; }   /* the top 9 bits */

/* Every directed edge of the window goes into a hash table, so that finding the neighbours takes one look per edge: comparing
 * every pair of triangles cost seconds of loading time on a large level. */
static void neighbours(const uint16_t *ix, unsigned nt)
{
    static int16_t head[BUCKETS], next[WINDOW * 3];
    memset(head, 0xFF, sizeof head);
    for (unsigned i = 3 * nt; i--;) {   /* backwards, so that each chain lists its triangles in order */
        const unsigned t = i / 3, e = i - 3 * t;
        const unsigned h = bucket(edge_key(ix[i], ix[3 * t + (e == 2 ? 0 : e + 1)]));
        next[i] = head[h];
        head[h] = (int16_t)i;
    }
    for (unsigned t = 0; t < nt; t++)
        for (unsigned e = 0; e < 3; e++) {
            const uint32_t back = edge_key(ix[3 * t + (e == 2 ? 0 : e + 1)], ix[3 * t + e]);   /* the edge the other way round */
            unsigned n = 0;
            for (int j = head[bucket(back)]; j >= 0 && n < PER_EDGE; j = next[j]) {
                const unsigned u = (unsigned)j / 3, f = (unsigned)j - 3 * u;
                if (u != t && edge_key(ix[j], ix[3 * u + (f == 2 ? 0 : f + 1)]) == back) g_adj[t][e][n++] = (uint8_t)u;
            }
            while (n < PER_EDGE) g_adj[t][e][n++] = NONE;
        }
}

/* The triangle that continues a strip from triangle t across its directed edge a->b, as an unused neighbour holding b->a.
 * *c = its third corner. With keep_order only the next triangle of the list will do. */
static unsigned across(const uint16_t *ix, unsigned t, uint16_t a, uint16_t b, int keep_order, uint16_t *c)
{
    for (unsigned e = 0; e < 3; e++) {
        const uint16_t p = ix[3 * t + e], q = ix[3 * t + (e + 1) % 3];
        if (!((p == a && q == b) || (p == b && q == a))) continue;
        for (unsigned n = 0; n < PER_EDGE; n++) {
            const unsigned u = g_adj[t][e][n];
            if (u == NONE) break;
            if (g_used[u] || (keep_order && u != t + 1u)) continue;
            for (unsigned r = 0; r < 3; r++)
                if (ix[3 * u + r] == b && ix[3 * u + (r + 1) % 3] == a) { *c = ix[3 * u + (r + 2) % 3]; return u; }
        }
    }
    return NONE;
}

/* The strip starting with triangle t turned by r: its triangles in got[], its corners in v[]. Leaves them marked used. */
static unsigned walk(const uint16_t *ix, unsigned t, unsigned r, int keep_order, uint8_t *got, uint16_t *v)
{
    unsigned n = 0;
    v[0] = ix[3 * t + r]; v[1] = ix[3 * t + (r + 1) % 3]; v[2] = ix[3 * t + (r + 2) % 3];
    got[n++] = (uint8_t)t;
    g_used[t] = 1;
    for (;;) {
        /* the next triangle shares the last two corners; every other one is wound backwards in strip order */
        const uint16_t p = v[n], q = v[n + 1];
        const uint16_t a = (n & 1u) ? p : q, b = (n & 1u) ? q : p;   /* the edge as the current last triangle has it */
        uint16_t c = 0;
        const unsigned u = across(ix, got[n - 1], a, b, keep_order, &c);
        if (u == NONE) return n;
        g_used[u] = 1;
        got[n] = (uint8_t)u;
        v[n + 2] = c;
        n++;
    }
}

static void unmark(const uint8_t *got, unsigned n)
{
    for (unsigned i = 0; i < n; i++) g_used[got[i]] = 0;
}

static unsigned free_neighbours(unsigned t)
{
    unsigned d = 0;
    for (unsigned e = 0; e < 3; e++)
        for (unsigned n = 0; n < PER_EDGE; n++) {
            const unsigned u = g_adj[t][e][n];
            if (u == NONE) break;
            if (!g_used[u]) { d++; break; }
        }
    return d;
}

/* Appends a strip of n triangles, cutting it where a run ends. */
static void emit(Out *o, const uint16_t *v, unsigned n)
{
    unsigned t = 0;
    while (t < n) {
        unsigned room = STRIP_RUN - o->n % STRIP_RUN;
        if (room < 3u) {
            while (o->n % STRIP_RUN) put(o, v[t], STRIP_SKIP);
            room = STRIP_RUN;
        }
        put(o, v[t], STRIP_SKIP);
        put(o, v[t + 1], STRIP_SKIP);
        for (room -= 2u; room && t < n; room--, t++) put(o, v[t + 2], (t & 1u) ? STRIP_ODD : STRIP_EVEN);
    }
}

unsigned strip_build(const uint16_t *ix, unsigned ntri, int keep_order, uint16_t *vert, uint8_t *flag)
{
    Out o = { vert, flag, 0 };
    for (unsigned from = 0; from < ntri; from += WINDOW) {
        const unsigned nt = ntri - from < WINDOW ? ntri - from : WINDOW;
        const uint16_t *w = ix + 3 * from;
        neighbours(w, nt);
        memset(g_used, 0, sizeof g_used);
        for (unsigned left = nt, first = 0; left;) {
            while (g_used[first]) first++;
            unsigned start = first;
            if (!keep_order) {   /* begin where there are fewest ways on, so that no triangle is left on its own */
                unsigned best = 4;
                for (unsigned t = first; t < nt && best; t++)
                    if (!g_used[t]) {
                        const unsigned d = free_neighbours(t);
                        if (d < best) { best = d; start = t; }
                    }
            }
            static uint8_t got[WINDOW];
            static uint16_t v[WINDOW + 2];
            unsigned len = 0, rot = 0;
            for (unsigned r = 0; r < 3; r++) {
                const unsigned n = walk(w, start, r, keep_order, got, v);
                unmark(got, n);
                if (n > len) { len = n; rot = r; }
            }
            walk(w, start, rot, keep_order, got, v);
            emit(&o, v, len);
            left -= len;
        }
    }
    if (o.n) {
        const uint16_t last = ix[3 * ntri - 1];
        while (o.n & 3u) put(&o, last, STRIP_SKIP);
    }
    return o.n;
}
