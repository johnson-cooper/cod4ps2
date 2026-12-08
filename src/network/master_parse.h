/* CoD4PS2 - reading a game server's info reply and the saved server list. Portable (tests/network/test_master.c).
 * The wire layout was read from the CoD4x client as a reference; no code is taken from it.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_MASTER_PARSE_H
#define COD4PS2_MASTER_PARSE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t ip[4];
    uint16_t port;      /* host order */
} NetAddr4;

typedef struct {
    NetAddr4 addr;
    char name[40], map[24], mode[8], version[8];
    uint8_t players, max_players, password, hardcore, answered;
    uint16_t ping_ms;
    int32_t protocol;
} ServerEntry;

/* Fills an entry from an `infoResponse` datagram (CoD4x or cod4-decomp). Returns 0 when it is not one. */
int master_parse_info(const uint8_t *data, size_t len, ServerEntry *e);

/* Reads an address list (servers.txt): one "a.b.c.d[:port]" per line (port 28960 if absent), '#' starts a comment,
 * other lines are skipped. Returns how many were written to out. `text` need not be terminated. */
unsigned master_parse_addresses(const char *text, size_t len, NetAddr4 *out, unsigned cap);

/* Whether `a` is one of the n addresses. */
int master_has_address(const NetAddr4 *list, unsigned n, const NetAddr4 *a);

/* Puts `a` first in the list of n addresses, moving it there if it is already listed; with the list at `cap` the
 * last one drops off. Returns the new count. */
unsigned master_remember(NetAddr4 *list, unsigned n, unsigned cap, const NetAddr4 *a);

/* Takes `a` out of the list. Returns the new count. */
unsigned master_forget(NetAddr4 *list, unsigned n, const NetAddr4 *a);

/* Writes the list as master_parse_addresses reads it, one full "a.b.c.d:port" line each. Returns the length. */
size_t master_write_addresses(const NetAddr4 *list, unsigned n, char *out, size_t cap);

#endif
