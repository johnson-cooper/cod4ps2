/* See netchan.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/netchan.h"

#include <string.h>

#define FRAGMENT_BIT 0x80000000u

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

void netchan_init(Netchan *c, uint8_t *frag_buf, uint32_t frag_cap)
{
    memset(c, 0, sizeof *c);
    c->frag_buf = frag_buf;
    c->frag_cap = frag_cap;
}

static void emit(Netchan *c, NetchanSend send, void *ctx, const uint8_t *d, size_t n)
{
    c->bytes_out += n;
    c->packets_out++;
    send(ctx, d, n);
}

int netchan_transmit(Netchan *c, const uint8_t *msg, uint32_t msg_len, NetchanSend send, void *ctx)
{
    uint8_t buf[NC_MAX_DATAGRAM];
    if (msg_len > NC_MAX_MESSAGE) return 0;
    c->out_seq = (c->out_seq + 1u) & ~FRAGMENT_BIT;
    uint32_t seq = c->out_seq;
    if (msg_len < NC_FRAGMENT_SIZE) {
        put32(buf, seq);
        if (msg_len) memcpy(buf + 4, msg, msg_len);
        emit(c, send, ctx, buf, 4u + msg_len);
        return 1;
    }
    uint32_t start = 0;
    for (;;) {
        uint32_t len = msg_len - start < NC_FRAGMENT_SIZE ? msg_len - start : NC_FRAGMENT_SIZE;
        put32(buf, seq | FRAGMENT_BIT);
        put16(buf + 4, start);
        put16(buf + 6, len);
        memcpy(buf + 8, msg + start, len);
        emit(c, send, ctx, buf, 8u + len);
        start += len;
        if (len < NC_FRAGMENT_SIZE) break;
        if (start == msg_len) {   /* ends exactly on a boundary: a final empty fragment */
            put32(buf, seq | FRAGMENT_BIT);
            put16(buf + 4, start);
            put16(buf + 6, 0);
            emit(c, send, ctx, buf, 8);
            break;
        }
    }
    return 1;
}

int netchan_process(Netchan *c, const uint8_t *pkt, size_t pkt_len, uint8_t *out, uint32_t out_cap, uint32_t *out_len)
{
    if (pkt_len < 4) return 0;
    c->bytes_in += pkt_len;
    c->packets_in++;
    uint32_t word = get32(pkt), seq = word & ~FRAGMENT_BIT;
    uint32_t ahead = (seq - c->in_seq) & ~FRAGMENT_BIT;   /* wrap-safe 31-bit forward distance */
    if (ahead == 0 || ahead >= (1u << 30)) return 0;      /* stale or duplicate */
    if (!(word & FRAGMENT_BIT)) {
        size_t n = pkt_len - 4;
        if (n > out_cap) return 0;
        c->dropped = ahead - 1;
        c->in_seq = seq;
        if (n) memcpy(out, pkt + 4, n);
        *out_len = (uint32_t)n;
        return 1;
    }
    if (pkt_len < 8) return 0;
    uint32_t start = get16(pkt + 4), len = get16(pkt + 6);
    const uint8_t *body = pkt + 8;
    if (pkt_len - 8 < len || len > NC_FRAGMENT_SIZE) return 0;
    uint32_t behind = (c->frag_seq - seq) & ~FRAGMENT_BIT;
    if (c->frag_mask != 0 && behind != 0 && behind < (1u << 30)) return 0;   /* fragment of an older message */
    if (start % NC_FRAGMENT_SIZE != 0 || start + len > NC_MAX_MESSAGE || start + len > c->frag_cap) return 0;
    if (seq != c->frag_seq) {
        c->frag_seq = seq;
        c->frag_mask = 0;
        c->frag_have_end = 0;
    }
    if (len) memcpy(c->frag_buf + start, body, len);
    c->frag_mask |= 1ull << (start / NC_FRAGMENT_SIZE);
    if (len < NC_FRAGMENT_SIZE) { c->frag_end = start + len; c->frag_have_end = 1; }
    if (!c->frag_have_end) return 0;
    uint32_t nfrag = c->frag_end / NC_FRAGMENT_SIZE + 1u;
    uint64_t want = nfrag >= 64 ? ~0ull : (1ull << nfrag) - 1ull;
    if ((c->frag_mask & want) != want) return 0;
    if (c->frag_end > out_cap) { c->frag_mask = 0; c->frag_have_end = 0; return 0; }
    c->frag_mask = 0;
    c->frag_have_end = 0;
    c->dropped = ahead - 1;
    c->in_seq = seq;
    memcpy(out, c->frag_buf, c->frag_end);
    *out_len = c->frag_end;
    return 1;
}
