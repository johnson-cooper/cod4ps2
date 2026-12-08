/* See conn.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/conn.h"

#include <stdio.h>
#include <string.h>

void conn_init(Conn *c, uint8_t *frag_buf, uint32_t frag_cap, uint16_t qport, const char *name)
{
    memset(c, 0, sizeof *c);
    c->qport = qport;
    snprintf(c->name, sizeof c->name, "%s", name ? name : "player");
    netchan_init(&c->chan, frag_buf, frag_cap);
}

static void send_request(Conn *c, uint32_t now, ConnSend send, void *ctx)
{
    uint8_t b[320];
    size_t n = 0;
    if (c->state == CONN_CHALLENGING) n = oob_encode_getchallenge(b, sizeof b);
    else if (c->state == CONN_CONNECTING) n = oob_encode_connect(b, sizeof b, c->challenge, OOB_PROTOCOL, c->qport, 0, c->name, "");
    if (n) { send(ctx, b, n); c->last_send_ms = now; }
}

void conn_begin(Conn *c, uint32_t now, ConnSend send, void *ctx)
{
    netchan_init(&c->chan, c->chan.frag_buf, c->chan.frag_cap);
    c->error[0] = 0;
    c->state = CONN_CHALLENGING;
    c->last_progress_ms = c->last_recv_ms = now;
    send_request(c, now, send, ctx);
}

void conn_disconnect(Conn *c, ConnSend send, void *ctx)
{
    uint8_t b[32];
    if (c->state == CONN_CONNECTING || c->state == CONN_CONNECTED) {
        size_t n = oob_encode_disconnect(b, sizeof b);
        for (int i = 0; i < 3 && n; i++) send(ctx, b, n);   /* unreliable: a few copies */
    }
    c->state = CONN_IDLE;
}

static void fail(Conn *c, const char *why) { c->state = CONN_FAILED; snprintf(c->error, sizeof c->error, "%s", why); }

void conn_update(Conn *c, uint32_t now, ConnSend send, void *ctx)
{
    if (c->state == CONN_CHALLENGING || c->state == CONN_CONNECTING) {
        if (now - c->last_progress_ms >= CONN_TIMEOUT_MS) { fail(c, "handshake timed out"); return; }
        if (now - c->last_send_ms >= CONN_RETRY_MS) send_request(c, now, send, ctx);
    } else if (c->state == CONN_CONNECTED) {
        if (now - c->last_recv_ms >= CONN_DEAD_MS) fail(c, "server stopped responding");
    }
}

int conn_receive(Conn *c, uint32_t now, const uint8_t *pkt, size_t len, uint8_t *msg, uint32_t msg_cap, uint32_t *msg_len, ConnSend send, void *ctx)
{
    if (c->state == CONN_IDLE || c->state == CONN_FAILED) return 0;
    if (oob_is(pkt, len)) {
        OobMsg m;
        if (!oob_parse(pkt, len, &m)) return 0;
        if (m.kind == OOB_CHALLENGE && c->state == CONN_CHALLENGING && m.xproto) {
            c->challenge = m.challenge;
            c->state = CONN_COD4X;
        } else if (m.kind == OOB_CHALLENGE && c->state == CONN_CHALLENGING) {
            c->challenge = m.challenge;
            c->state = CONN_CONNECTING;
            c->last_progress_ms = now;
            send_request(c, now, send, ctx);
        } else if (m.kind == OOB_CONNECT_RESPONSE && c->state == CONN_CONNECTING) {
            c->state = CONN_CONNECTED;
            c->last_progress_ms = c->last_recv_ms = now;
        } else if (m.kind == OOB_ERROR) {
            fail(c, m.text);
        }
        return 0;
    }
    if (c->state != CONN_CONNECTED) return 0;
    c->last_recv_ms = now;
    return netchan_process(&c->chan, pkt, len, msg, msg_cap, msg_len);
}

int conn_send_message(Conn *c, const uint8_t *msg, uint32_t len, ConnSend send, void *ctx)
{
    if (c->state != CONN_CONNECTED) return 0;
    return netchan_transmit(&c->chan, msg, len, send, ctx);
}
