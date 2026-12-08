/* Client connection state machine of the native protocol: getchallenge -> challengeResponse -> connect -> connectResponse -> netchan.
 * Time-driven and transport-agnostic (the caller owns the socket and the clock); bounded work per call, no allocation.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef CONN_H
#define CONN_H
#include "network/netchan.h"
#include "network/oob.h"

/* CONN_COD4X: the server answered the challenge as CoD4x does. This machine stops there; the caller takes over with
 * `challenge` (network/cod4x.h). */
typedef enum { CONN_IDLE = 0, CONN_CHALLENGING, CONN_CONNECTING, CONN_CONNECTED, CONN_FAILED, CONN_COD4X } ConnState;

#define CONN_RETRY_MS 2000u      /* resend the current request this often */
#define CONN_TIMEOUT_MS 10000u   /* give up on the handshake after this long without progress */
#define CONN_DEAD_MS 15000u      /* a connected client with no datagram for this long is disconnected */

typedef struct {
    ConnState state;
    uint32_t challenge, last_send_ms, last_progress_ms, last_recv_ms;
    uint16_t qport;
    char name[32];
    char error[256];
    Netchan chan;
} Conn;

typedef void (*ConnSend)(void *ctx, const uint8_t *data, size_t len);

void conn_init(Conn *c, uint8_t *frag_buf, uint32_t frag_cap, uint16_t qport, const char *name);
void conn_begin(Conn *c, uint32_t now_ms, ConnSend send, void *ctx);
void conn_disconnect(Conn *c, ConnSend send, void *ctx);
/* Resends and timeouts; call once per frame. */
void conn_update(Conn *c, uint32_t now_ms, ConnSend send, void *ctx);
/* Feeds one datagram from the server. Returns 1 and fills msg/msg_len when a netchan message completed (CONN_CONNECTED only). */
int conn_receive(Conn *c, uint32_t now_ms, const uint8_t *pkt, size_t len, uint8_t *msg, uint32_t msg_cap, uint32_t *msg_len, ConnSend send, void *ctx);
/* Sends a message over the channel (CONN_CONNECTED only). */
int conn_send_message(Conn *c, const uint8_t *msg, uint32_t len, ConnSend send, void *ctx);

#endif
