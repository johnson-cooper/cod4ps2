/* CoD4PS2 - UDP transport over the PS2 network adapter (DEV9 + SMAP + NETMAN IOP modules, lwIP on the EE through ps2ip).
 * Non-blocking after start-up; all per-frame work is bounded (one DHCP poll per second, a few datagrams per call).
 * Only built for the EE. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_NET_UDP_H
#define COD4PS2_NET_UDP_H

#include <stddef.h>
#include <stdint.h>

typedef enum { NET_OFF = 0, NET_DHCP, NET_READY, NET_FAILED } NetState;

/* Loads the IOP modules and starts ps2ip with DHCP. Blocks for the module loads only (boot time). Returns 1 if the stack came up. */
int net_start(void);
/* Call once per frame with a millisecond clock: tracks DHCP and opens the socket when an address is bound. */
void net_poll(uint32_t now_ms);
NetState net_state(void);
/* "a.b.c.d" or "a.b.c.d:port" (default port 28960). Returns 1 if it parsed. */
int net_set_server(const char *text);
/* Optional static address (call before net_start); without it DHCP is used. Each is "a.b.c.d". Returns 1 if all parsed. */
int net_set_static(const char *ip, const char *mask, const char *gw);
int net_has_server(void);
/* Forgets the server (after leaving it) and drops what is still queued from it. */
void net_clear_server(void);
/* ConnSend-compatible: sends one datagram to the server. */
void net_send(void *ctx, const uint8_t *data, size_t len);
/* Non-blocking: copies one waiting datagram from the server into buf; returns its length, or 0 if none. */
size_t net_recv(uint8_t *buf, size_t cap);
/* For the join screen of a console, which has no log: whether the port has a link, the addresses in use, whether the
 * router answers a small query of ours, how many sends and ethernet frames went out and arrived, and the driver's error counts. Needs NET_READY; call once a frame. */
#define NET_DIAG_LINES 6
void net_diag(char out[NET_DIAG_LINES][48]);
/* "NET OFF", "NET DHCP...", "NET 192.168.1.20 -> 192.168.1.2:28960", ... for the overlay. */
const char *net_status(void);

#endif
