/* Desktop test of network/conn.c against a scripted in-process "server". SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <string.h>

#include "network/conn.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)

typedef struct { uint8_t d[8][400]; size_t n[8]; int cnt; } Out;
static void snd(void *ctx, const uint8_t *p, size_t n) { Out *o = ctx; if (o->cnt < 8) { memcpy(o->d[o->cnt], p, n); o->n[o->cnt++] = n; } }
static int starts(const Out *o, int i, const char *s) { size_t l = strlen(s); return o->n[i] >= 4 + l && !memcmp(o->d[i] + 4, s, l); }
static size_t oob(uint8_t *b, const char *t) { memset(b, 0xff, 4); memcpy(b + 4, t, strlen(t)); return 4 + strlen(t); }

static uint8_t fb[NC_MAX_MESSAGE], msg[4096];

int main(void)
{
    Conn c; Out o; uint8_t pk[400]; uint32_t ml;
    /* happy path */
    conn_init(&c, fb, sizeof fb, 777, "Tester"); memset(&o, 0, sizeof o);
    conn_begin(&c, 1000, snd, &o);
    CHECK(c.state == CONN_CHALLENGING && o.cnt == 1 && starts(&o, 0, "getchallenge"));
    conn_update(&c, 1500, snd, &o); CHECK(o.cnt == 1);                      /* not yet due */
    conn_update(&c, 3100, snd, &o); CHECK(o.cnt == 2 && starts(&o, 1, "getchallenge"));   /* retry */
    conn_receive(&c, 3200, pk, oob(pk, "challengeResponse 555"), msg, sizeof msg, &ml, snd, &o);
    CHECK(c.state == CONN_CONNECTING && o.cnt == 3 && starts(&o, 2, "connect 555 28 777 0 \"Tester\" \"\""));
    conn_receive(&c, 3300, pk, oob(pk, "connectResponse"), msg, sizeof msg, &ml, snd, &o);
    CHECK(c.state == CONN_CONNECTED);
    /* data: server netchan -> client */
    Netchan srv; netchan_init(&srv, fb + 0, 0);   /* sender side needs no reassembly buffer */
    Out so; memset(&so, 0, sizeof so);
    netchan_transmit(&srv, (const uint8_t *)"snap", 4, snd, &so);
    CHECK(conn_receive(&c, 3400, so.d[0], so.n[0], msg, sizeof msg, &ml, snd, &o) && ml == 4 && !memcmp(msg, "snap", 4));
    memset(&o, 0, sizeof o);
    CHECK(conn_send_message(&c, (const uint8_t *)"cmd", 3, snd, &o) && o.cnt == 1 && o.n[0] == 7);
    conn_update(&c, 3400 + CONN_DEAD_MS, snd, &o); CHECK(c.state == CONN_FAILED);
    /* a stray connectResponse while challenging is ignored; handshake timeout */
    conn_init(&c, fb, sizeof fb, 1, "x"); memset(&o, 0, sizeof o);
    conn_begin(&c, 0, snd, &o);
    conn_receive(&c, 10, pk, oob(pk, "connectResponse"), msg, sizeof msg, &ml, snd, &o); CHECK(c.state == CONN_CHALLENGING);
    conn_update(&c, CONN_TIMEOUT_MS, snd, &o); CHECK(c.state == CONN_FAILED && strstr(c.error, "timed out"));
    /* server error */
    conn_init(&c, fb, sizeof fb, 1, "x"); memset(&o, 0, sizeof o);
    conn_begin(&c, 0, snd, &o);
    conn_receive(&c, 10, pk, oob(pk, "error Server is full\n"), msg, sizeof msg, &ml, snd, &o);
    CHECK(c.state == CONN_FAILED && !strcmp(c.error, "Server is full"));
    /* a CoD4x challenge hands over to the caller: no connect request of this protocol is sent */
    conn_init(&c, fb, sizeof fb, 1, "x"); memset(&o, 0, sizeof o);
    conn_begin(&c, 0, snd, &o); conn_receive(&c, 1, pk, oob(pk, "challengeResponse -7 0 0 xproto 18"), msg, sizeof msg, &ml, snd, &o);
    CHECK(c.state == CONN_COD4X && c.challenge == (uint32_t)-7 && o.cnt == 1);
    conn_update(&c, CONN_TIMEOUT_MS * 2, snd, &o); CHECK(c.state == CONN_COD4X && o.cnt == 1);
    /* disconnect sends three copies once connected; idle sends nothing */
    conn_init(&c, fb, sizeof fb, 1, "x"); memset(&o, 0, sizeof o);
    conn_begin(&c, 0, snd, &o); conn_receive(&c, 1, pk, oob(pk, "challengeResponse 1"), msg, sizeof msg, &ml, snd, &o);
    memset(&o, 0, sizeof o); conn_disconnect(&c, snd, &o); CHECK(o.cnt == 3 && starts(&o, 0, "disconnect") && c.state == CONN_IDLE);
    memset(&o, 0, sizeof o); conn_disconnect(&c, snd, &o); CHECK(o.cnt == 0);
    printf(g_fail ? "RESULT: FAIL (%d)\n" : "RESULT: PASS\n", g_fail);
    return g_fail != 0;
}
