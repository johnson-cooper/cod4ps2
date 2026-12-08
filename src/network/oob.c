/* See oob.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/oob.h"

#include <stdio.h>
#include <string.h>

int oob_is(const uint8_t *p, size_t n) { return n >= 4 && p[0] == 0xff && p[1] == 0xff && p[2] == 0xff && p[3] == 0xff; }

static size_t finish(uint8_t *out, size_t cap, const char *text)
{
    size_t n = strlen(text);
    if (n + 4 > cap) return 0;
    memset(out, 0xff, 4);
    memcpy(out + 4, text, n);
    return n + 4;
}

/* "text" with " \n \r replaced by ' (Rust `quote`), truncated to fit. */
static void quote(char *dst, size_t cap, const char *s)
{
    size_t i = 0;
    if (cap < 3) { if (cap) dst[0] = 0; return; }
    dst[i++] = '"';
    for (; *s && i + 2 < cap; s++) dst[i++] = (*s == '"' || *s == '\n' || *s == '\r') ? '\'' : *s;
    dst[i++] = '"';
    dst[i] = 0;
}

size_t oob_encode_getchallenge(uint8_t *out, size_t cap) { return finish(out, cap, "getchallenge"); }
size_t oob_encode_disconnect(uint8_t *out, size_t cap) { return finish(out, cap, "disconnect"); }

size_t oob_encode_getinfo(uint8_t *out, size_t cap, uint32_t challenge)
{
    char t[40];
    snprintf(t, sizeof t, "getinfo %lu", (unsigned long)challenge);
    return finish(out, cap, t);
}

size_t oob_encode_connect(uint8_t *out, size_t cap, uint32_t challenge, uint32_t protocol, uint16_t qport, uint32_t pure, const char *name, const char *password)
{
    char qn[96], qp[96], t[300];
    quote(qn, sizeof qn, name ? name : "");
    quote(qp, sizeof qp, password ? password : "");
    snprintf(t, sizeof t, "connect %lu %lu %u %lu %s %s", (unsigned long)challenge, (unsigned long)protocol, (unsigned)qport, (unsigned long)pure, qn, qp);
    return finish(out, cap, t);
}

static int parse_u32(const char *s, uint32_t *v)
{
    while (*s == ' ') s++;
    if (*s < '0' || *s > '9') return 0;
    uint64_t x = 0;
    for (; *s >= '0' && *s <= '9'; s++) { x = x * 10 + (uint64_t)(*s - '0'); if (x > 0xffffffffull) return 0; }
    while (*s == ' ') s++;
    if (*s) return 0;
    *v = (uint32_t)x;
    return 1;
}

/* CoD4x: "<signed challenge> <n> 0 xproto <version>". Returns 0 for anything else. */
static int parse_xchallenge(const char *s, uint32_t *v)
{
    const int negative = *s == '-';
    if (negative) s++;
    if (*s < '0' || *s > '9') return 0;
    uint64_t x = 0;
    for (; *s >= '0' && *s <= '9'; s++) { x = x * 10 + (uint64_t)(*s - '0'); if (x > 0xffffffffull) return 0; }
    if (*s != ' ' || !strstr(s, " xproto ")) return 0;
    *v = negative ? 0u - (uint32_t)x : (uint32_t)x;
    return 1;
}

#define BS 0x5c   /* backslash: the info-string separator */

static void parse_info(OobMsg *m, const char *s)
{
    /* key-value pairs separated by backslashes, with a leading backslash: like Rust split then skip(1); a trailing key without a value is dropped */
    m->n_kv = 0;
    if (*s == BS) s++; else if (*s) return;
    while (*s && m->n_kv < OOB_MAX_KV) {
        const char *k = s; while (*s && *s != BS) s++;
        if (!*s) break;   /* key with no value */
        size_t kl = (size_t)(s - k); s++;
        const char *v = s; while (*s && *s != BS) s++;
        size_t vl = (size_t)(s - v);
        if (*s) s++;
        if (kl >= OOB_STR) kl = OOB_STR - 1;
        if (vl >= OOB_STR) vl = OOB_STR - 1;
        memcpy(m->key[m->n_kv], k, kl); m->key[m->n_kv][kl] = 0;
        memcpy(m->val[m->n_kv], v, vl); m->val[m->n_kv][vl] = 0;
        m->n_kv++;
    }
}

int oob_parse(const uint8_t *pkt, size_t len, OobMsg *m)
{
    char t[1400];
    memset(m, 0, sizeof *m);
    if (!oob_is(pkt, len)) return 0;
    size_t n = len - 4;
    if (n >= sizeof t) n = sizeof t - 1;
    memcpy(t, pkt + 4, n);
    t[n] = 0;
    n = strlen(t);                                  /* stop at an embedded NUL */
    while (n && (t[n - 1] == '\n')) t[--n] = 0;
    char *rest = strchr(t, ' ');
    if (rest) *rest++ = 0; else rest = t + n;
    if (!strcmp(t, "challengeResponse")) {
        if (!parse_u32(rest, &m->challenge)) {
            if (!parse_xchallenge(rest, &m->challenge)) return 0;
            m->xproto = 1;
        }
        m->kind = OOB_CHALLENGE;
    } else if (!strcmp(t, "connectResponse")) {
        m->kind = OOB_CONNECT_RESPONSE;
    } else if (!strcmp(t, "infoResponse")) {
        m->kind = OOB_INFO_RESPONSE;
        parse_info(m, rest);
    } else if (!strcmp(t, "error")) {
        m->kind = OOB_ERROR;
        snprintf(m->text, sizeof m->text, "%s", rest);
    } else {
        m->kind = OOB_OTHER;
    }
    return 1;
}

const char *oob_info_get(const OobMsg *m, const char *key)
{
    for (int i = 0; i < m->n_kv; i++) if (!strcmp(m->key[i], key)) return m->val[i];
    return NULL;
}
