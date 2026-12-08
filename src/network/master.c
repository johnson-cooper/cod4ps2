/* SPDX-License-Identifier: GPL-3.0-only */
#include "network/master.h"

#include <delaythread.h>
#include <kernel.h>
#include <stdio.h>
#include <string.h>

#include <ps2ip.h>
#include <lwip/sockets.h>

#include "core/common.h"

#define QUERY_PRIORITY 0x5a   /* below the network stack, above the game loop: its calls block */

static ServerEntry g_list[BROWSER_MAX];
static uint32_t g_sent[BROWSER_MAX];
static NetAddr4 g_saved[BROWSER_SAVED_MAX];
static unsigned g_saves, g_count, g_have_local;
static int g_changed;
static volatile int g_busy;
static char g_status[48] = "";
static uint8_t g_stack[8192] __attribute__((aligned(16)));

void browser_load(const char *text, size_t len)
{
    g_saves = text ? master_parse_addresses(text, len, g_saved, BROWSER_SAVED_MAX) : 0u;
}

void browser_remember(const NetAddr4 *a)
{
    if (!a->port || (g_saves && master_has_address(g_saved, 1, a))) return;   /* already first */
    g_saves = master_remember(g_saved, g_saves, BROWSER_SAVED_MAX, a);
    g_changed = 1;
}

int browser_forget(unsigned i)
{
    if (g_busy || i >= g_count || browser_is_local(i)) return 0;
    g_saves = master_forget(g_saved, g_saves, &g_list[i].addr);
    for (unsigned k = i + 1u; k < g_count; k++) g_list[k - 1u] = g_list[k];
    g_count--;
    g_changed = 1;
    return 1;
}

int browser_take_changed(void)
{
    const int c = g_changed;
    g_changed = 0;
    return c;
}

size_t browser_save_text(char *out, size_t cap) { return master_write_addresses(g_saved, g_saves, out, cap); }

int browser_busy(void) { return g_busy; }
const char *browser_status(void) { return g_status; }
unsigned browser_count(void) { return g_count; }
const ServerEntry *browser_entry(unsigned i) { return &g_list[i < BROWSER_MAX ? i : 0]; }
int browser_is_local(unsigned i) { return i == 0 && g_have_local; }

/* Takes every waiting info reply. */
static unsigned collect(int s)
{
    static uint8_t pkt[1400];
    unsigned taken = 0;
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        const int n = lwip_recvfrom(s, pkt, sizeof pkt, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
        if (n <= 0) return taken;
        for (unsigned i = 0; i < g_count; i++) {
            if (g_list[i].answered) continue;
            if (memcmp(g_list[i].addr.ip, &from.sin_addr.s_addr, 4) != 0 || g_list[i].addr.port != ntohs(from.sin_port)) continue;
            ServerEntry e;
            memset(&e, 0, sizeof e);
            e.addr = g_list[i].addr;
            if (!master_parse_info(pkt, (size_t)n, &e)) break;
            const uint32_t ms = (ee_cycles() - g_sent[i]) / (294912000u / 1000u);
            e.ping_ms = (uint16_t)(ms > 999u ? 999u : ms);
            e.answered = 1;
            g_list[i] = e;
            taken++;
            break;
        }
    }
}

static void query_thread(void *arg)
{
    (void)arg;
    unsigned answered = 0;
    const int s = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
        static const char query[] = "\xff\xff\xff\xffgetinfo 1";
        for (unsigned i = 0; i < g_count; i++) {
            struct sockaddr_in to;
            memset(&to, 0, sizeof to);
            to.sin_family = AF_INET;
            to.sin_port = htons(g_list[i].addr.port);
            memcpy(&to.sin_addr.s_addr, g_list[i].addr.ip, 4);
            g_sent[i] = ee_cycles();
            lwip_sendto(s, query, sizeof query - 1, 0, (struct sockaddr *)&to, sizeof to);
            for (int w = 0; w < 3; w++) { DelayThread(5000); answered += collect(s); }   /* the stack holds only a couple of unread datagrams */
        }
        for (int w = 0; w < 100 && answered < g_count; w++) { DelayThread(10000); answered += collect(s); }
        lwip_close(s);
    }
    snprintf(g_status, sizeof g_status, "%u OF %u ANSWERED", answered, g_count);
    printf("browser: %u listed, %u answered\n", g_count, answered);
    g_busy = 0;
    ExitDeleteThread();
}

static void list_add(const NetAddr4 *a)
{
    ServerEntry *e = &g_list[g_count++];
    memset(e, 0, sizeof *e);
    e->addr = *a;
}

void browser_refresh(const char *local, int net_ready)
{
    if (g_busy) return;
    NetAddr4 own;
    g_count = 0;
    g_have_local = local && master_parse_addresses(local, strlen(local), &own, 1) == 1;
    if (g_have_local) list_add(&own);
    for (unsigned i = 0; i < g_saves; i++)
        if (!g_have_local || !master_has_address(&own, 1, &g_saved[i])) list_add(&g_saved[i]);
    g_status[0] = 0;
    if (!net_ready || !g_count) return;
    snprintf(g_status, sizeof g_status, "ASKING YOUR SERVERS");
    g_busy = 1;
    ee_thread_t t;
    memset(&t, 0, sizeof t);
    t.func = (void *)query_thread;
    t.stack = g_stack;
    t.stack_size = sizeof g_stack;
    extern void *_gp;
    t.gp_reg = &_gp;
    t.initial_priority = QUERY_PRIORITY;
    const int id = CreateThread(&t);
    if (id < 0 || StartThread(id, NULL) < 0) { g_busy = 0; snprintf(g_status, sizeof g_status, "NO THREAD FOR THE QUERY"); }
}
