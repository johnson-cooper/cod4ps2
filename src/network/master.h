/* CoD4PS2 - the server browser: the server of server.txt and the servers joined before (cod4ps2/servers.txt), each
 * asked for its info on its own thread so the menu stays live. EE only. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_MASTER_H
#define COD4PS2_MASTER_H

#include "network/master_parse.h"

#define BROWSER_SAVED_MAX 32
#define BROWSER_MAX (BROWSER_SAVED_MAX + 1)   /* and the one of server.txt */

/* The text of cod4ps2/servers.txt (may be NULL), read once at start. */
void browser_load(const char *text, size_t len);
/* A join succeeded: puts the server first on the saved list. */
void browser_remember(const NetAddr4 *a);
/* Takes entry i off the saved list. Returns 0 for the server.txt entry and while a refresh runs. */
int browser_forget(unsigned i);
/* 1 once after the saved list changed: the caller writes browser_save_text to cod4ps2/servers.txt. */
int browser_take_changed(void);
size_t browser_save_text(char *out, size_t cap);

/* Lists `local` ("a.b.c.d[:port]", may be NULL) first and then the saved servers, and, with the network up, asks each
 * for its info; does nothing while that runs. Servers that do not answer stay listed. */
void browser_refresh(const char *local, int net_ready);
int browser_busy(void);
const char *browser_status(void);
unsigned browser_count(void);
const ServerEntry *browser_entry(unsigned i);
int browser_is_local(unsigned i);

#endif
