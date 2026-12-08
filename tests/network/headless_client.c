/* A second player without a screen, for testing against a running cod4e-server on a desktop: it joins with the same network code as the
 * PS2 client, answers the team and class menus, walks, turns and fires, and prints what it sees once a second.
 * Usage: headless_client [ip] [seconds] [name] [hunt|hunt-ahead] [lag ms]. With "hunt" it turns to the nearest other
 * player where a screen would draw it (one snapshot behind) and fires, stamping its commands with that same time as the
 * PS2 client does; "hunt-ahead" stamps them ahead of the newest snapshot instead, which loses lag compensation. "lag ms"
 * holds its packets back to imitate a slower link. Shots, hitmarkers and kills are counted. Windows (winsock). SPDX-License-Identifier: GPL-3.0-only */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "network/conn.h"
#include "network/session.h"

static SOCKET g_sock;
static struct sockaddr_in g_server;

static void send_udp(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    sendto(g_sock, (const char *)p, (int)n, 0, (const struct sockaddr *)&g_server, sizeof g_server);
}

static uint8_t g_frag[NC_MAX_MESSAGE], g_msg[NC_MAX_MESSAGE];
static Session g_sess;

/* packets held back to imitate a slower link */
#define HELD 64
static struct { uint32_t due; int len; uint8_t data[600]; } g_held[HELD];
static unsigned g_head, g_tail;
static uint32_t g_lag, g_now;
static void send_late(void *ctx, const uint8_t *p, size_t n)
{
    if (!g_lag || n > sizeof g_held[0].data || g_head - g_tail >= HELD) { send_udp(ctx, p, n); return; }
    g_held[g_head % HELD].due = g_now + g_lag;
    g_held[g_head % HELD].len = (int)n;
    memcpy(g_held[g_head % HELD].data, p, n);
    g_head++;
}

int main(int argc, char **argv)
{
    const char *ip = argc > 1 ? argv[1] : "127.0.0.1";
    const uint32_t seconds = argc > 2 ? (uint32_t)atoi(argv[2]) : 60u;
    const char *name = argc > 3 ? argv[3] : "headless";
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 1;
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long nonblocking = 1;
    ioctlsocket(g_sock, FIONBIO, &nonblocking);
    g_server.sin_family = AF_INET;
    g_server.sin_port = htons(28960);
    if (inet_pton(AF_INET, ip, &g_server.sin_addr) != 1) return 1;

    Conn conn;
    const uint32_t start = GetTickCount();
    const uint16_t qport = (uint16_t)(start ^ (start >> 16));
    conn_init(&conn, g_frag, sizeof g_frag, qport, name);
    session_init(&g_sess, qport);
    conn_begin(&conn, 0, send_udp, NULL);

    uint32_t last_send = 0, last_report = 0, menu_seq = 0, map_seq = 0, snap_rx = 0, last_snaps = 0;
    int sent_join = 0, ever_joined = 0;
    const int hunt = argc > 4 && strncmp(argv[4], "hunt", 4) == 0;
    const int ahead = argc > 4 && strcmp(argv[4], "hunt-ahead") == 0;
    g_lag = argc > 5 ? (uint32_t)atoi(argv[5]) : 0u;
    int32_t last_time = 0, prev_ammo = -1;
    uint32_t shots = 0;
    uint32_t own_kills = 0, kills_seen = 0, target_since = 0;
    int target = -1;
    float target_dist = 0.0f;
    for (;;) {
        const uint32_t now = GetTickCount() - start;
        if (now > seconds * 1000u || conn.state == CONN_FAILED) break;
        g_now = now;
        while (g_tail != g_head && (int32_t)(now - g_held[g_tail % HELD].due) >= 0) {
            send_udp(NULL, g_held[g_tail % HELD].data, (size_t)g_held[g_tail % HELD].len);
            g_tail++;
        }
        conn_update(&conn, now, send_udp, NULL);
        for (;;) {
            uint8_t pkt[1500];
            const int len = recvfrom(g_sock, (char *)pkt, sizeof pkt, 0, NULL, NULL);
            if (len <= 0) break;
            uint32_t mlen = 0;
            if (conn_receive(&conn, now, pkt, (size_t)len, g_msg, sizeof g_msg, &mlen, send_udp, NULL) && conn.state == CONN_CONNECTED) {
                session_on_message(&g_sess, g_msg, mlen);
                if (g_sess.snaps_ok != last_snaps) { last_snaps = g_sess.snaps_ok; snap_rx = now; }
            }
        }
        while (kills_seen < g_sess.kill_seq) {
            const unsigned k = kills_seen++ % SESSION_KILLS;
            if (g_sess.kills[k].killer == g_sess.client_num && g_sess.kills[k].victim != g_sess.client_num) own_kills++;
        }
        if (conn.state == CONN_CONNECTED) {
            if (g_sess.map_seq != map_seq) {
                if (map_seq) { sent_join = 0; g_sess.snaps_ok = 0; g_sess.n_cmds = 0; }
                map_seq = g_sess.map_seq;
                printf("%6.1f map %s\n", now / 1000.0, g_sess.map_name);
            }
            if (g_sess.snaps_ok && !sent_join) { sent_join = 1; session_command(&g_sess, "statsdone"); }
            if (g_sess.menu_seq != menu_seq && g_sess.have_server_id) {
                char cmd[SESSION_CMD_MAX];
                menu_seq = g_sess.menu_seq;
                cmd[0] = 0;
                if (strcmp(g_sess.open_menu, "team_marinesopfor") == 0) snprintf(cmd, sizeof cmd, "mr %d team_marinesopfor autoassign", g_sess.server_id);
                else if (strncmp(g_sess.open_menu, "changeclass_", 12) == 0) snprintf(cmd, sizeof cmd, "mr %d changeclass assault_mp", g_sess.server_id);
                if (cmd[0]) session_command(&g_sess, cmd);
            }
            if (now - last_send >= 50u) {
                uint8_t out[256];
                if (g_sess.snaps_ok) {
                    UserCmd uc;
                    memset(&uc, 0, sizeof uc);
                    uc.server_time = g_sess.snap_time + (int32_t)(now - snap_rx);
                    const int32_t span = g_sess.snap_time - g_sess.prev_snap_time;
                    const int32_t drawn_at = uc.server_time - (span > 0 && span < 200 ? span : 50);
                    float alpha = span > 0 ? (float)(drawn_at - g_sess.prev_snap_time) / (float)span : 1.0f;
                    alpha = alpha < 0.0f ? 0.0f : alpha > 1.0f ? 1.0f : alpha;
                    if (hunt && !ahead) uc.server_time = drawn_at > last_time || last_time - drawn_at > 1000 ? drawn_at : last_time + 1;
                    last_time = uc.server_time;
                    uc.angles[1] = (int32_t)(now * 8u) & 0xffff;   /* a slow turn */
                    uc.forwardmove = (now % 4000u) < 1500u ? 127 : 0;
                    uc.buttons = (now % 900u) < 100u ? 1 : 0;      /* fire */
                    uc.weapon = (uint8_t)(g_sess.ps_weapon ? g_sess.ps_weapon : g_sess.inv_selected);
                    if (hunt) {   /* face a player and fire in bursts; try another one every few seconds (it may be a team mate) */
                        const struct SessEnt *t = NULL;
                        float best = 1e12f;
                        for (uint32_t i = 0; i < g_sess.n_ents; i++) {
                            const struct SessEnt *e = &g_sess.ents[i];
                            if (e->etype != 1 || e->num == g_sess.client_num || (e->eflags & 4u)) continue;
                            if ((int)e->num == target && now - target_since < 4000u) { t = e; break; }
                            if ((int)e->num == target) continue;
                            const float dx = e->origin[0] - g_sess.origin[0], dy = e->origin[1] - g_sess.origin[1];
                            if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; t = e; }
                        }
                        uc.buttons = 0;
                        uc.forwardmove = 0;
                        if (t) {
                            if ((int)t->num != target) { target = t->num; target_since = now; }
                            float at[3] = { t->origin[0], t->origin[1], t->origin[2] };
                            for (uint32_t i = 0; i < g_sess.n_prev; i++)
                                if (g_sess.prev_ents[i].num == t->num) {
                                    for (int a = 0; a < 3; a++) at[a] = g_sess.prev_ents[i].origin[a] + (t->origin[a] - g_sess.prev_ents[i].origin[a]) * alpha;
                                    break;
                                }
                            const float dx = at[0] - g_sess.origin[0], dy = at[1] - g_sess.origin[1];
                            const float dz = at[2] + 40.0f - (g_sess.origin[2] + g_sess.view_height);
                            target_dist = sqrtf(dx * dx + dy * dy);
                            const float aim[3] = { -atan2f(dz, target_dist) * 57.29578f, atan2f(dy, dx) * 57.29578f, 0.0f };
                            for (int a = 0; a < 3; a++) uc.angles[a] = (int32_t)((aim[a] - g_sess.delta_angles[a]) * (65536.0f / 360.0f)) & 0xffff;
                            uc.forwardmove = target_dist > 200.0f ? 127 : 0;
                            uc.buttons = (now % 500u) < 300u ? 1 : 0;
                        }
                        if (now % 12000u > 11000u) uc.buttons = 1 << 4;   /* reload now and then */
                    }
                    session_push_cmd(&g_sess, &uc);
                }
                {   /* rounds that left any clip since the last look: shots fired */
                    int32_t ammo = 0;
                    for (int k = 0; k < 128; k++) ammo += g_sess.inv_clip[k];
                    if (prev_ammo > ammo && prev_ammo - ammo < 8 && g_sess.health > 0) shots += (uint32_t)(prev_ammo - ammo);
                    prev_ammo = ammo;
                }
                const uint32_t n = session_build(&g_sess, out, sizeof out);
                if (n) conn_send_message(&conn, out, n, send_late, NULL);
                last_send = now;
            }
            if (now - last_report >= 1000u && g_sess.snaps_ok) {
                unsigned players = 0;
                for (uint32_t i = 0; i < g_sess.n_ents; i++)
                    if (g_sess.ents[i].etype == 1) players++;
                if (g_sess.health > 0) ever_joined = 1;
                last_report = now;
                printf("%6.1f client %u hp %d players %u kills %u snaps %u bad %u names:", now / 1000.0, (unsigned)g_sess.client_num,
                       (int)g_sess.health, players, (unsigned)g_sess.kill_seq, (unsigned)g_sess.snaps_ok, (unsigned)g_sess.snaps_bad);
                for (int i = 0; i < SESSION_CLIENTS; i++)
                    if (g_sess.names[i][0]) printf(" %s", g_sess.names[i]);
                printf(" | team %u of", (unsigned)(g_sess.client_num < SESSION_CLIENTS ? g_sess.team[g_sess.client_num] : 0));
                for (int i = 0; i < 6; i++) printf(" %u", (unsigned)g_sess.team[i]);
                printf(" | shots %u hitmarks %u own kills %u target %d at %.0f\n", (unsigned)shots, (unsigned)g_sess.hit_seq, (unsigned)own_kills, target, (double)target_dist);
                fflush(stdout);
            }
        }
        Sleep(5);
    }
    printf("end: state %d %s, %s\n", (int)conn.state, conn.state == CONN_FAILED ? conn.error : "", ever_joined ? "spawned" : "never spawned");
    conn_disconnect(&conn, send_udp, NULL);
    closesocket(g_sock);
    WSACleanup();
    return ever_joined ? 0 : 1;
}
