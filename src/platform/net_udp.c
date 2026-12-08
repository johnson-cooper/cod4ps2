/* See net_udp.h. SPDX-License-Identifier: GPL-3.0-only */
#include "core/common.h"
#include "platform/net_udp.h"

#include <kernel.h>
#include <iopheap.h>
#include <sbv_patches.h>
#include <loadfile.h>
#include <netman.h>
#include <ps2ip.h>
#include <sifrpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lwip/netif.h>
#include <lwip/sockets.h>

#include "dev9_irx.h"
#include "netman_irx.h"
#include "smap_irx.h"

/* from lwip/tcpip.h, which does not compile with this SDK package: runs `function` on the stack's own thread */
err_t tcpip_callback(void (*function)(void *), void *ctx);

#define NETIF_NAME "sm0"
#define DEFAULT_PORT 28960u

static NetState g_state;
static int g_sock = -1;
static struct sockaddr_in g_server;
static int g_have_server;
static int g_static;
static uint32_t g_sip, g_smask, g_sgw;   /* host order */
static uint32_t g_start_ms, g_last_poll_ms;
static int g_started_ms;
static char g_status[96] = "NET OFF";

static void open_socket(const t_ip_info *info);

/* The lwIP build has room for only two received datagrams that nobody has read yet (MEMP_NUM_NETBUF), and a server message of more
 * than 2,400 bytes arrives as three or more. A thread above lwIP's own priority (0x58) takes each one as it lands and keeps it here. */
#define RX_SLOTS 16u
#define RX_SIZE 1500u
#define RX_PRIORITY 0x50
#define MAIN_PRIORITY 0x60
static uint8_t g_rx[RX_SLOTS][RX_SIZE];
static uint16_t g_rx_len[RX_SLOTS];
static volatile unsigned g_rx_head, g_rx_tail;   /* head: written by the receive thread only; tail: by net_recv only */
static uint8_t g_rx_stack[8192] __attribute__((aligned(16)));
static volatile unsigned g_rx_any, g_rx_server;   /* datagrams from anyone, and from the server */
static uint32_t g_ip, g_gw;                       /* host order, once the socket is open */
static unsigned g_tx, g_tx_failed, g_link_mended;

static void send_counted(int sock, const void *data, size_t len, const struct sockaddr_in *to)
{
    if (lwip_sendto(sock, data, len, 0, (const struct sockaddr *)to, sizeof *to) < 0) g_tx_failed++;
    else g_tx++;
}

/* Ethernet frames between the stack and the driver. A send the stack accepts may still be waiting for an address
 * lookup, and a datagram count says nothing about whether anything at all reaches the console: these do. */
static volatile unsigned g_frames_in, g_frames_out, g_frames_bad;
static netif_input_fn g_stack_input;
static netif_linkoutput_fn g_driver_output;

static err_t count_input(struct pbuf *p, struct netif *n)
{
    g_frames_in++;
    return g_stack_input(p, n);
}

static err_t count_output(struct netif *n, struct pbuf *p)
{
    const err_t e = g_driver_output(n, p);
    if (e == ERR_OK) g_frames_out++;
    else g_frames_bad++;
    return e;
}

static void count_frames(void)
{
    struct netif *n = netif_find(NETIF_NAME);
    if (!n || !n->input || !n->linkoutput || g_stack_input) return;
    g_stack_input = n->input;
    g_driver_output = n->linkoutput;
    n->input = count_input;
    n->linkoutput = count_output;
}

static void mark_link_up(void *netif) { netif_set_link_up((struct netif *)netif); }

/* lwIP sends nothing over an interface it believes has no link. A console takes seconds to negotiate one; if the
 * driver has it and the stack missed the news, tell the stack. Returns what the stack believes. */
static int stack_link(int driver_up)
{
    struct netif *n = netif_find(NETIF_NAME);
    if (!n) return 0;
    if (netif_is_link_up(n)) return 1;
    if (driver_up && tcpip_callback(mark_link_up, n) == ERR_OK) g_link_mended++;
    return 0;
}

static int driver_link(void) { return NetManIoctl(NETMAN_NETIF_IOCTL_GET_LINK_STATUS, NULL, 0, NULL, 0) == NETMAN_NETIF_ETH_LINK_STATE_UP; }

static void rx_thread(void *arg)
{
    (void)arg;
    static uint8_t spill[RX_SIZE];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        const unsigned head = g_rx_head;
        const int full = head - g_rx_tail >= RX_SLOTS;   /* then read and drop, as the network would */
        uint8_t *to = full ? spill : g_rx[head % RX_SLOTS];
        const int n = lwip_recvfrom(g_sock, to, RX_SIZE, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) continue;
        g_rx_any++;
        if (g_have_server && (from.sin_addr.s_addr != g_server.sin_addr.s_addr || from.sin_port != g_server.sin_port)) continue;   /* only the server */
        g_rx_server++;
        if (full) {   /* full when we began to wait, which can be long ago: drop it only if the queue is still full */
            if (head - g_rx_tail >= RX_SLOTS) continue;
            memcpy(g_rx[head % RX_SLOTS], spill, (size_t)n);
        }
        g_rx_len[head % RX_SLOTS] = (uint16_t)n;
        __asm__ volatile("" ::: "memory");
        g_rx_head = head + 1u;
    }
}

static int rx_start(void)
{
    ee_thread_t t;
    memset(&t, 0, sizeof t);
    t.func = (void *)rx_thread;
    t.stack = g_rx_stack;
    t.stack_size = sizeof g_rx_stack;
    t.gp_reg = &_gp;
    t.initial_priority = RX_PRIORITY;
    const int id = CreateThread(&t);
    return id >= 0 && StartThread(id, NULL) >= 0;
}

static int load_buf(const char *name, void *irx, unsigned size)
{
    int ret = 0;
    int id = SifExecModuleBuffer(irx, size, 0, NULL, &ret);
    printf("net: %s: id %d ret %d size %u\n", name, id, ret, size); fflush(stdout);
    if (id < 0 || ret == 1) {   /* ret 1 = the module returned "no residence" */
        printf("net: module %s failed (id %d ret %d)\n", name, id, ret);
        snprintf(g_status, sizeof g_status, "NET MODULE %s FAILED (%d, %d)", name, id, ret);
        return 0;
    }
    return 1;
}

int net_start(void)
{
    SifInitRpc(0);
    SifLoadFileInit();
    SifInitIopHeap();
    if (sbv_patch_enable_lmb() != 0) printf("net: sbv_patch_enable_lmb failed\n");
    if (!load_buf("dev9", dev9_irx, size_dev9_irx) || !load_buf("netman", netman_irx, size_netman_irx) || !load_buf("smap", smap_irx, size_smap_irx)) {
        g_state = NET_FAILED;
        return 0;
    }
    /* The game loop starts at priority 1, above every network thread: they would only run while it happened to block, so
     * an address was slow to arrive and datagrams came in clumps. Put it below them (a larger number) before they start;
     * it still has the CPU whenever they are idle. */
    ChangeThreadPriority(GetThreadId(), MAIN_PRIORITY);
    if (NetManInit() != 0) {
        printf("net: NetManInit failed\n");
        g_state = NET_FAILED;
        snprintf(g_status, sizeof g_status, "NET MANAGER FAILED");
        return 0;
    }
    struct ip4_addr ip, mask, gw;
    IP4_ADDR(&ip, 0, 0, 0, 0);
    IP4_ADDR(&mask, 0, 0, 0, 0);
    IP4_ADDR(&gw, 0, 0, 0, 0);
    if (ps2ipInit(&ip, &mask, &gw) < 0) {
        printf("net: ps2ipInit failed\n");
        g_state = NET_FAILED;
        snprintf(g_status, sizeof g_status, "NET STACK FAILED");
        return 0;
    }
    count_frames();
    t_ip_info info;
    int gc = ps2ip_getconfig((char *)NETIF_NAME, &info);
    int sc = -1;
    if (gc >= 0) {
        if (g_static) {
            info.dhcp_enabled = 0;
            info.ipaddr.s_addr = htonl(g_sip);
            info.netmask.s_addr = htonl(g_smask);
            info.gw.s_addr = htonl(g_sgw);
        } else {
            info.dhcp_enabled = 1;
        }
        sc = ps2ip_setconfig(&info);
    }
    printf("net: getconfig %d setconfig %d\n", gc, sc);
    if (g_static && gc >= 0 && sc >= 0) {
        open_socket(&info);
        return g_state == NET_READY;
    }
    g_state = NET_DHCP;
    snprintf(g_status, sizeof g_status, "NET DHCP...");
    printf("net: modules loaded, ps2ip up, waiting for DHCP\n");
    return 1;
}

int net_set_server(const char *text)
{
    char host[32];
    unsigned port = DEFAULT_PORT;
    size_t n = 0;
    while (text[n] && text[n] != ':' && text[n] != '\r' && text[n] != '\n' && n + 1 < sizeof host) { host[n] = text[n]; n++; }
    host[n] = 0;
    if (text[n] == ':') port = (unsigned)atoi(text + n + 1);
    unsigned a, b, c, d;
    if (sscanf(host, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255 || port == 0 || port > 65535) return 0;
    memset(&g_server, 0, sizeof g_server);
    g_server.sin_family = AF_INET;
    g_server.sin_port = htons((uint16_t)port);
    g_server.sin_addr.s_addr = htonl((a << 24) | (b << 16) | (c << 8) | d);
    g_rx_tail = g_rx_head;   /* what a server we have left kept sending: it would fill the queue ahead of this one's answer */
    g_have_server = 1;
    return 1;
}

static int parse_ip(const char *t, uint32_t *out)
{
    unsigned a, b, c, d;
    if (sscanf(t, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255) return 0;
    *out = (a << 24) | (b << 16) | (c << 8) | d;
    return 1;
}

int net_set_static(const char *ip, const char *mask, const char *gw)
{
    if (!parse_ip(ip, &g_sip) || !parse_ip(mask, &g_smask) || !parse_ip(gw, &g_sgw)) return 0;
    g_static = 1;
    return 1;
}

int net_has_server(void) { return g_have_server; }
void net_clear_server(void) { g_have_server = 0; g_rx_tail = g_rx_head; }
NetState net_state(void) { return g_state; }
const char *net_status(void) { return g_status; }

static void open_socket(const t_ip_info *info)
{
    g_sock = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock < 0) {
        g_state = NET_FAILED;
        snprintf(g_status, sizeof g_status, "NET SOCKET FAILED");
        return;
    }
    struct sockaddr_in me;
    memset(&me, 0, sizeof me);
    me.sin_family = AF_INET;
    /* lwIP would hand out the same first port on every boot, and a server still holding the previous session would take
     * this one for it: pick the port from the cycle counter instead */
    me.sin_port = htons((uint16_t)(49152u + ((ee_cycles() >> 5) % 16000u)));
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (lwip_bind(g_sock, (struct sockaddr *)&me, sizeof me) < 0) {
        g_state = NET_FAILED;
        snprintf(g_status, sizeof g_status, "NET BIND FAILED");
        return;
    }
    if (!rx_start()) {
        g_state = NET_FAILED;
        snprintf(g_status, sizeof g_status, "NET THREAD FAILED");
        return;
    }
    g_state = NET_READY;
    g_ip = ntohl(info->ipaddr.s_addr);
    g_gw = ntohl(info->gw.s_addr);
    unsigned a = g_ip;
    if (g_have_server) {
        unsigned s = ntohl(g_server.sin_addr.s_addr);
        snprintf(g_status, sizeof g_status, "NET %u.%u.%u.%u -> %u.%u.%u.%u:%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255,
                 s >> 24, (s >> 16) & 255, (s >> 8) & 255, s & 255, (unsigned)ntohs(g_server.sin_port));
    } else {
        snprintf(g_status, sizeof g_status, "NET %u.%u.%u.%u (NO SERVER)", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
    }
    printf("net: %s\n", g_status);
}

void net_poll(uint32_t now_ms)
{
    if (!g_started_ms) { g_started_ms = 1; g_start_ms = g_last_poll_ms = now_ms; }
    if (g_state != NET_DHCP && g_state != NET_READY) return;
    if (now_ms - g_last_poll_ms < 1000u) return;   /* one poll a second */
    g_last_poll_ms = now_ms;
    if (g_state == NET_READY) {
        static unsigned checks;
        if (checks < 60u) { checks++; stack_link(driver_link()); }   /* the first minute is when a link settles */
        return;
    }
    stack_link(driver_link());
    t_ip_info info;
    int gc = ps2ip_getconfig((char *)NETIF_NAME, &info);
    if (gc >= 0 && ((now_ms / 1000u) % 4u) == 0u) printf("net: dhcp enabled %u status %u ip %08x\n", (unsigned)info.dhcp_enabled, (unsigned)info.dhcp_status, (unsigned)info.ipaddr.s_addr);
    if (gc >= 0 && info.dhcp_status == DHCP_STATE_BOUND) {
        open_socket(&info);
        return;
    }
    /* No time limit: a cable plugged in late, or a slow bridge, still gets there. Say where it stands. */
    const unsigned waited = (unsigned)((now_ms - g_start_ms) / 1000u);
    if (!driver_link())
        snprintf(g_status, sizeof g_status, "NO LINK ON THE NETWORK PORT (%u S)", waited);
    else
        snprintf(g_status, sizeof g_status, "LINK UP, NO ADDRESS FROM DHCP YET (%u S)", waited);
}

/* A name-server query for the root, which home routers answer. Returns 1 once the router has replied. */
static int router_answers(void)
{
    static const uint8_t query[] = { 0x43, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 1 };
    static int sock = -1, answered;
    static uint32_t asked_at;
    if (answered || !g_gw) return answered;
    if (sock < 0) sock = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return 0;
    static uint8_t reply[600];
    if (lwip_recv(sock, reply, sizeof reply, MSG_DONTWAIT) >= 2 && reply[0] == query[0] && reply[1] == query[1]) {
        answered = 1;
        lwip_close(sock);
        sock = -1;
    } else if (!asked_at || ee_cycles() - asked_at > 294912000u) {   /* once a second */
        struct sockaddr_in to;
        memset(&to, 0, sizeof to);
        to.sin_family = AF_INET;
        to.sin_port = htons(53);
        to.sin_addr.s_addr = htonl(g_gw);
        send_counted(sock, query, sizeof query, &to);
        asked_at = ee_cycles() | 1u;
    }
    return answered;
}

void net_diag(char out[NET_DIAG_LINES][48])
{
    static const char *const modes[] = { "", " 10M HALF", " 10M FULL", " 100M HALF", " 100M FULL" };
    static int link, mode, stack;
    static struct NetManEthStatus st;
    static uint32_t looked_at;
    if (!looked_at || ee_cycles() - looked_at > 294912000u) {
        looked_at = ee_cycles() | 1u;
        link = driver_link();
        stack = stack_link(link);
        if (NetManIoctl(NETMAN_NETIF_IOCTL_ETH_GET_STATUS, NULL, 0, &st, sizeof st) < 0) memset(&st, 0, sizeof st);
        mode = NetManIoctl(NETMAN_NETIF_IOCTL_ETH_GET_LINK_MODE, NULL, 0, NULL, 0) & 0x0f;
    }
    snprintf(out[0], 48, "NETWORK PORT  %s%s", link ? "LINK UP" : "NO LINK", link && mode >= 0 && mode < 5 ? modes[mode] : "");
    snprintf(out[1], 48, "PS2 %u.%u.%u.%u  ROUTER %u.%u.%u.%u", (unsigned)(g_ip >> 24), (unsigned)((g_ip >> 16) & 255), (unsigned)((g_ip >> 8) & 255),
             (unsigned)(g_ip & 255), (unsigned)(g_gw >> 24), (unsigned)((g_gw >> 16) & 255), (unsigned)((g_gw >> 8) & 255), (unsigned)(g_gw & 255));
    snprintf(out[2], 48, "ROUTER REPLIES  %s", router_answers() ? "YES" : "NOT YET");
    snprintf(out[3], 48, "FRAMES OUT %u BAD %u IN %u  SERVER %u", g_frames_out, g_frames_bad, g_frames_in, g_rx_server);
    snprintf(out[4], 48, "STACK LINK %s%s  SENT %u FAILED %u", stack ? "UP" : "DOWN", g_link_mended ? " (MENDED)" : "", g_tx, g_tx_failed);
    snprintf(out[5], 48, "DRIVER RX %u/%u/%u  TX %u/%u", (unsigned)st.stats.RxDroppedFrameCount, (unsigned)st.stats.RxErrorCount,
             (unsigned)st.stats.RxAllocFail, (unsigned)st.stats.TxDroppedFrameCount, (unsigned)st.stats.TxErrorCount);
}

void net_send(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    if (g_state != NET_READY || !g_have_server) return;
    send_counted(g_sock, data, len, &g_server);
}

size_t net_recv(uint8_t *buf, size_t cap)
{
    if (g_state != NET_READY) return 0;
    const unsigned tail = g_rx_tail;
    if (tail == g_rx_head) return 0;
    const size_t n = g_rx_len[tail % RX_SLOTS] < cap ? g_rx_len[tail % RX_SLOTS] : cap;
    memcpy(buf, g_rx[tail % RX_SLOTS], n);
    __asm__ volatile("" ::: "memory");
    g_rx_tail = tail + 1u;
    return n;
}
