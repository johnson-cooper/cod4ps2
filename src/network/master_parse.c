/* SPDX-License-Identifier: GPL-3.0-only */
#include "network/master_parse.h"

#include <stdio.h>
#include <string.h>

#define SEP 92   /* the backslash that separates entries and info keys */

/* Copies printable text, dropping the ^0..^9 colour codes. */
static void clean(char *out, size_t cap, const uint8_t *s, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len && n + 1 < cap; i++) {
        if (s[i] == '^' && i + 1 < len && s[i + 1] >= '0' && s[i + 1] <= '9') { i++; continue; }
        if (s[i] >= 32 && s[i] < 127) out[n++] = (char)s[i];
    }
    out[n] = 0;
}

static long number(const uint8_t *s, size_t len)
{
    long v = 0;
    for (size_t i = 0; i < len && s[i] >= '0' && s[i] <= '9' && v < 1000000L; i++) v = v * 10 + (s[i] - '0');
    return v;
}

int master_parse_info(const uint8_t *data, size_t len, ServerEntry *e)
{
    static const char head[] = "infoResponse";
    if (len < 4 + sizeof head || memcmp(data, "\xff\xff\xff\xff", 4) != 0 || memcmp(data + 4, head, sizeof head - 1) != 0) return 0;
    size_t i = 4 + sizeof head - 1;
    while (i < len && data[i] != SEP) i++;
    int any = 0;
    while (i < len && data[i] == SEP) {
        const size_t k = ++i;
        while (i < len && data[i] != SEP) i++;
        if (i >= len) break;
        const size_t klen = i - k, v = ++i;
        while (i < len && data[i] != SEP && data[i] != '\n' && data[i] != 0) i++;
        const size_t vlen = i - v;
        const uint8_t *key = data + k, *val = data + v;
#define IS(name) (klen == sizeof name - 1 && memcmp(key, name, klen) == 0)
        if (IS("hostname")) clean(e->name, sizeof e->name, val, vlen);
        else if (IS("mapname")) clean(e->map, sizeof e->map, val, vlen);
        else if (IS("gametype")) clean(e->mode, sizeof e->mode, val, vlen);
        else if (IS("shortversion")) clean(e->version, sizeof e->version, val, vlen);
        else if (IS("clients")) { const long x = number(val, vlen); e->players = (uint8_t)(x > 255 ? 255 : x); }
        else if (IS("sv_maxclients")) { const long x = number(val, vlen); e->max_players = (uint8_t)(x > 255 ? 255 : x); }
        else if (IS("protocol")) e->protocol = (int32_t)number(val, vlen);
        else if (IS("pswrd")) e->password = number(val, vlen) != 0;
        else if (IS("hc")) e->hardcore = number(val, vlen) != 0;
#undef IS
        any = 1;
    }
    return any;
}

/* A decimal number of at most `max`, advancing *p. Returns -1 when there is none or it is larger. */
static long field_number(const char **p, const char *end, long max)
{
    const char *s = *p;
    long v = 0;
    while (s < end && *s >= '0' && *s <= '9' && v <= max) v = v * 10 + (*s++ - '0');
    if (s == *p || v > max) return -1;
    *p = s;
    return v;
}

static int blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

unsigned master_parse_addresses(const char *text, size_t len, NetAddr4 *out, unsigned cap)
{
    const char *p = text, *const end = text + len;
    unsigned n = 0;
    while (p < end && n < cap) {
        const char *eol = p;
        while (eol < end && *eol != '\n') eol++;
        const char *s = p;
        p = eol < end ? eol + 1 : end;
        while (s < eol && blank(*s)) s++;
        NetAddr4 a;
        long port = 28960;
        int k = 0;
        for (; k < 4; k++) {
            if (k && (s >= eol || *s++ != '.')) break;
            const long v = field_number(&s, eol, 255);
            if (v < 0) break;
            a.ip[k] = (uint8_t)v;
        }
        if (k < 4) continue;
        if (s < eol && *s == ':') { s++; port = field_number(&s, eol, 65535); }
        while (s < eol && blank(*s)) s++;
        if (port <= 0 || (s < eol && *s != '#')) continue;
        a.port = (uint16_t)port;
        out[n++] = a;
    }
    return n;
}

int master_has_address(const NetAddr4 *list, unsigned n, const NetAddr4 *a)
{
    for (unsigned i = 0; i < n; i++)
        if (memcmp(list[i].ip, a->ip, 4) == 0 && list[i].port == a->port) return 1;
    return 0;
}

unsigned master_remember(NetAddr4 *list, unsigned n, unsigned cap, const NetAddr4 *a)
{
    const NetAddr4 first = *a;   /* `a` may point into the list */
    unsigned at = 0;
    while (at < n && (memcmp(list[at].ip, first.ip, 4) != 0 || list[at].port != first.port)) at++;
    if (at == n) { if (n < cap) n++; else if (cap) at = cap - 1u; else return 0; }
    for (unsigned i = at < n ? at : n - 1u; i > 0; i--) list[i] = list[i - 1u];
    list[0] = first;
    return n;
}

unsigned master_forget(NetAddr4 *list, unsigned n, const NetAddr4 *a)
{
    const NetAddr4 gone = *a;
    unsigned kept = 0;
    for (unsigned i = 0; i < n; i++)
        if (memcmp(list[i].ip, gone.ip, 4) != 0 || list[i].port != gone.port) list[kept++] = list[i];
    return kept;
}

size_t master_write_addresses(const NetAddr4 *list, unsigned n, char *out, size_t cap)
{
    size_t len = 0;
    if (cap) out[0] = 0;
    for (unsigned i = 0; i < n; i++) {
        const NetAddr4 *a = &list[i];
        const int w = snprintf(out + len, cap - len, "%u.%u.%u.%u:%u\n", a->ip[0], a->ip[1], a->ip[2], a->ip[3], (unsigned)a->port);
        if (w < 0 || (size_t)w >= cap - len) { if (cap) out[len] = 0; break; }
        len += (size_t)w;
    }
    return len;
}
