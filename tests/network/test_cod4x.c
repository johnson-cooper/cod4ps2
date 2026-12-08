/* Desktop test of the CoD4x join (game state, then server messages and the disconnect) against made-up server packets
 * and a made-up compression table (no game data).
 * SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <string.h>

#include "network/cod4x.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

#define QPORT 4242u

static uint8_t sent[64][256];
static size_t sent_len[64];
static unsigned n_sent;

static void snd(void *ctx, const uint8_t *d, size_t n)
{
    (void)ctx;
    memcpy(sent[n_sent % 64], d, n < 256 ? n : 256);
    sent_len[n_sent % 64] = n;
    n_sent++;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* ---- a made-up reliable stream ---- */

static uint8_t stream[4096];
static size_t n_stream;

static void s8(uint8_t v) { stream[n_stream++] = v; }
static void s32(uint32_t v) { put32(stream + n_stream, v); n_stream += 4; }
static void str(const char *t) { const size_t n = strlen(t) + 1; memcpy(stream + n_stream, t, n); n_stream += n; }

static size_t message_start(uint32_t command) { const size_t at = n_stream; s32(0); s32(command); return at; }
static void message_end(size_t at) { put32(stream + at, (uint32_t)(n_stream - at - 4)); }

/* some other message, the stats request, then a game state */
static void make_stream(void)
{
    n_stream = 0;
    size_t at = message_start(12); s32(1234); message_end(at);
    at = message_start(9); s8(0); message_end(at);
    at = message_start(1);
    s8(1); s32(2);          /* game state, command sequence */
    s8(2); s32(4);          /* four configstrings */
    s32(0); str("\\sv_pure\\0\\sv_maxclients\\18\\sv_hostname\\^5Test ^7Server\\mapname\\mp_shipment\\g_gametype\\war");
    s32(1); str("\\sv_serverid\\-70000\\sv_cheats\\0");
    s32(2); str("");
    s32(900); str("some string");
    for (int i = 0; i < 50; i++) s8((uint8_t)(i * 37));   /* baselines: opaque here */
    s8(7);
    s32(5); s32(3); s32(0x89abcdefu); s32(0);
    message_end(at);
}

static size_t reliable(uint8_t *p, int32_t fragment, int32_t ack, const uint8_t *data, size_t len)
{
    put32(p, 0xfffffff0u);
    p[4] = QPORT & 255u; p[5] = QPORT >> 8;
    put32(p + 6, (uint32_t)fragment);
    put32(p + 10, (uint32_t)ack);
    p[14] = 0; p[15] = 1;                       /* one selective acknowledgement, to be skipped */
    p[16] = p[17] = p[18] = p[19] = 0;
    p[20] = 20; p[21] = 0;
    p[22] = (uint8_t)len; p[23] = (uint8_t)(len >> 8);
    if (len) memcpy(p + 24, data, len);
    return 24 + len;
}

static uint32_t get(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static size_t oob(uint8_t *p, const char *text) { memset(p, 0xff, 4); memcpy(p + 4, text, strlen(text)); return 4 + strlen(text); }

static void connected(Cod4x *c)
{
    uint8_t pk[64];
    x4_begin(c, -12345, QPORT, "Te\"st\\", 0, snd, NULL);
    x4_receive(c, 10, pk, oob(pk, "connectResponse "), snd, NULL);
}

static void feed(Cod4x *c, size_t piece)
{
    uint8_t pk[1500];
    int32_t fragment = 0;
    for (size_t at = 0; at < n_stream; at += piece, fragment++) {
        const size_t n = n_stream - at < piece ? n_stream - at : piece;
        const size_t len = reliable(pk, fragment, 0, stream + at, n);
        x4_receive(c, 20, pk, reliable(pk, fragment + 3, 0, stream, 8), snd, NULL);   /* a later one first: dropped */
        reliable(pk, fragment, 0, stream + at, n);
        x4_receive(c, 20, pk, len, snd, NULL);
        x4_receive(c, 20, pk, len, snd, NULL);                                        /* and once again: a duplicate */
        x4_update(c, 20, snd, NULL);
    }
}

/* ---- netchan messages, as a server makes them ---- */

static Huff huff;
static uint8_t frag[8192];
static uint8_t ops[4096];
static size_t n_ops;

static void make_table(uint8_t *t)
{
    for (uint32_t i = 0; i < 256; i++) put32(t + 4 * i, i == 0 ? 20000u : 1000u + (i * 37u) % 256u * 3u);
}

static void o8(uint8_t v) { ops[n_ops++] = v; }
static void o32(uint32_t v) { put32(ops + n_ops, v); n_ops += 4; }
static void ostr(const char *t) { const size_t n = strlen(t) + 1; memcpy(ops + n_ops, t, n); n_ops += n; }
static void command(int32_t seq, const char *t) { o8(4); o32((uint32_t)seq); ostr(t); }

/* Compresses and scrambles `ops` as netchan message `seq`; returns the size of its data. */
static uint32_t server_data(uint32_t seq, uint8_t *data, uint32_t cap)
{
    put32(data, 0);
    const uint32_t m = huff_encode(&huff, ops, (uint32_t)n_ops, data + 4, cap - 4);
    for (uint32_t i = 0; i < m; i++) data[4 + i] ^= (uint8_t)((uint32_t)-12345 ^ seq);
    return m + 4;
}

static void deliver(Cod4x *c, uint32_t now, uint32_t seq)
{
    static uint8_t data[8192], pk[1400];
    const uint32_t n = server_data(seq, data, sizeof data);
    if (n < X4_FRAGMENT) {
        put32(pk, seq);
        memcpy(pk + 4, data, n);
        x4_receive(c, now, pk, 4 + n, snd, NULL);
        return;
    }
    for (uint32_t at = 0;; at += X4_FRAGMENT) {
        const uint32_t size = n - at < X4_FRAGMENT ? n - at : X4_FRAGMENT;
        put32(pk, seq | 0x80000000u);
        put32(pk + 4, at);
        pk[8] = (uint8_t)size; pk[9] = (uint8_t)(size >> 8);
        memcpy(pk + 10, data + at, size);
        x4_receive(c, now, pk, 10 + size, snd, NULL);
        if (size < X4_FRAGMENT) break;
    }
}

/* Undoes what the client did to its packet `k`, as the server would knowing command `key_text`; returns the operations. */
static uint32_t client_ops(unsigned k, const char *key_text, uint8_t *out, uint32_t cap)
{
    const uint8_t *p = sent[k];
    const uint32_t m = (uint32_t)sent_len[k] - 22;
    uint8_t plain[256];
    uint8_t key = (uint8_t)((uint32_t)-12345 ^ get(p + 6) ^ get(p + 10));
    for (uint32_t i = 0, j = 0; i < m; i++, j++) {
        if (key_text[0] && !key_text[j]) j = 0;
        if (key_text[0]) key ^= (uint8_t)((uint8_t)key_text[j] << (i & 1u));
        plain[i] = p[22 + i] ^ key;
    }
    uint32_t at = 0, n = 0;
    int v;
    while (n < cap && (v = huff_next(&huff, plain, m, &at)) >= 0) out[n++] = (uint8_t)v;
    return n;
}

static void live(Cod4x *c)
{
    make_stream();
    connected(c);
    x4_enable(c, &huff, frag, sizeof frag);
    feed(c, 200);
}

/* the server has the answer to its stats request: it is not sent again */
static void stats_taken(Cod4x *c)
{
    uint8_t pk[64];
    x4_receive(c, 20, pk, reliable(pk, -1, 1, NULL, 0), snd, NULL);
}

static void test_messages(void)
{
    static Cod4x c;
    uint8_t table[HUFF_TABLE_BYTES], coded[600], back[600];
    make_table(table);
    CHECK(huff_build(&huff, table) == 1);
    uint8_t all[256];
    for (int i = 0; i < 256; i++) all[i] = (uint8_t)i;
    const uint32_t m = huff_encode(&huff, all, 256, coded, sizeof coded);
    CHECK(m > 0 && huff_encode(&huff, all, 256, coded + 400, 10) == 0);
    uint32_t at = 0;
    for (int i = 0; i < 256; i++) back[i] = (uint8_t)huff_next(&huff, coded, m, &at);
    CHECK(memcmp(all, back, 256) == 0);
    static Huff bad;
    uint8_t skew[HUFF_TABLE_BYTES];
    memcpy(skew, table, sizeof skew);
    put32(skew + 40, 0);
    CHECK(huff_build(&bad, skew) == 0);
    for (uint32_t i = 0; i < 256; i++) put32(skew + 4 * i, i < 20 ? 1u << i : 1u);
    CHECK(huff_build(&bad, skew) == 0);

    live(&c);
    CHECK(c.state == X4_LIVE && c.gs.server_id == -70000);
    n_sent = 0;
    x4_update(&c, 200, snd, NULL);
    CHECK(n_sent == 1 && get(sent[0]) == 0xfffffff0u);   /* unacknowledged stats go again, but no match message before the first one */
    stats_taken(&c);
    n_sent = 0;
    x4_update(&c, 400, snd, NULL);
    CHECK(n_sent == 0);

    n_ops = 0;
    command(1, "d 3 something");
    command(2, "h \"\x15^2Bob: hello\"");
    o8(11); o32(6); o8(1); ostr("Bob"); ostr("");
    o8(0);
    o8(7);
    deliver(&c, 300, 10);
    CHECK(c.state == X4_LIVE && c.commands == 2 && c.messages == 1 && c.unread == 0);
    CHECK(strcmp(c.command, "h \"\x15^2Bob: hello\"") == 0 && c.command_ack == 2);
    deliver(&c, 310, 10);                                  /* the same datagram again */
    deliver(&c, 320, 11);                                  /* the commands sent again */
    CHECK(c.commands == 2 && c.messages == 2);

    n_sent = 0;
    x4_update(&c, 500, snd, NULL);
    CHECK(n_sent == 1);
    CHECK(get(sent[0] + 6) == (uint32_t)-70000 && get(sent[0] + 10) == 11 && get(sent[0] + 14) == 2 && get(sent[0] + 18) == 6);
    uint8_t got[64];
    CHECK(client_ops(0, "h \"\x15^2Bob: hello\"", got, sizeof got) >= 1 && got[0] == 3);

    /* a message in fragments */
    char big[901];
    for (int i = 0; i < 900; i++) big[i] = (char)(1 + (i * 7) % 250);
    big[900] = 0;
    n_ops = 0;
    command(3, big);
    command(4, big);
    command(5, "e \"joined\"");
    o8(7);
    deliver(&c, 600, 20);
    CHECK(c.commands == 5 && c.unread == 0 && strcmp(c.command, "e \"joined\"") == 0);

    /* something unknown is noted and what came before it is kept */
    n_ops = 0;
    command(6, "c \"x\"");
    o8(99);
    deliver(&c, 700, 21);
    CHECK(c.commands == 6 && c.unread == 1 && c.state == X4_LIVE);

    /* short and cut packets */
    n_ops = 0;
    command(7, "h \"cut\"");
    o8(7);
    {
        uint8_t data[200], pk[204];
        const uint32_t n = server_data(30, data, sizeof data);
        put32(pk, 30);
        memcpy(pk + 4, data, n);
        for (uint32_t cut = 0; cut < n / 2; cut++) {
            uint8_t copy[204];
            put32(pk, 30 + cut);
            memcpy(copy, pk, cut);
            x4_receive(&c, 710, copy, cut, snd, NULL);
        }
        CHECK(c.state == X4_LIVE);
    }

    n_sent = 0;
    x4_disconnect(&c, snd, NULL);
    CHECK(c.state == X4_IDLE && n_sent == 3);
    const uint32_t k = client_ops(0, "c \"x\"", got, sizeof got);
    CHECK(k >= 16 && got[0] == 0x1a && get(got + 1) == 1 && strcmp((const char *)got + 5, "disconnect") == 0);
    n_sent = 0;
    x4_disconnect(&c, snd, NULL);
    CHECK(n_sent == 0);

    /* a new level: the game state again, while the command numbers carry on */
    live(&c);
    n_ops = 0;
    command(1, "d 1 a");
    o8(7);
    deliver(&c, 100, 5);
    make_stream();
    {
        static uint8_t pk[1500];
        const size_t len = reliable(pk, c.rx_next, 0, stream, n_stream);
        x4_receive(&c, 200, pk, len, snd, NULL);
    }
    CHECK(c.state == X4_LIVE && c.command_ack == 1 && c.gs.configstrings == 4);

    n_ops = 0;
    command(2, "w \"EXE_KICKED\" PB");
    o8(7);
    deliver(&c, 300, 6);
    CHECK(c.state == X4_FAILED && strcmp(c.error, "DROPPED: EXE_KICKED") == 0);

    live(&c);
    x4_update(&c, 20 + X4_DEAD_MS, snd, NULL);
    CHECK(c.state == X4_FAILED);
}

int main(void)
{
    static Cod4x c;
    test_messages();

    n_sent = 0;
    x4_begin(&c, -12345, QPORT, "Te\"st\\", 0, snd, NULL);
    CHECK(c.state == X4_CONNECTING && n_sent == 1);
    const char *want = "\xff\xff\xff\xff" "connect \"\\protocol\\21\\challenge\\-12345\\qport\\4242\\name\\Test\\xver\\CoD4PS2\\rate\\25000\\snaps\\20\"";
    CHECK(sent_len[0] == strlen(want) && memcmp(sent[0], want, sent_len[0]) == 0);
    x4_update(&c, 1999, snd, NULL);
    CHECK(n_sent == 1);
    x4_update(&c, 2000, snd, NULL);
    CHECK(n_sent == 2);
    x4_update(&c, X4_CONNECT_MS, snd, NULL);
    CHECK(c.state == X4_FAILED && strstr(c.error, "NO ANSWER"));

    make_stream();
    static const size_t pieces[] = { 1200, 100, 17, 7, 1 };
    for (unsigned k = 0; k < sizeof pieces / sizeof pieces[0]; k++) {
        connected(&c);
        CHECK(c.state == X4_LOADING);
        feed(&c, pieces[k]);
        CHECK(c.state == X4_GAMESTATE);
        const X4Gamestate *g = &c.gs;
        CHECK(g->configstrings == 4 && g->nonempty == 3 && g->rest_bytes == 50);
        CHECK(g->command_sequence == 2 && g->config_sequence == 5 && g->client_num == 3 && g->checksum_feed == (int32_t)0x89abcdefu);
        CHECK(g->server_id == -70000 && g->max_clients == 18);
        CHECK(strcmp(g->hostname, "Test Server") == 0 && strcmp(g->map, "mp_shipment") == 0 && strcmp(g->gametype, "war") == 0);
        CHECK(c.bytes_in <= n_stream);
        const unsigned after = n_sent;
        x4_update(&c, 100000, snd, NULL);
        CHECK(n_sent == after && c.state == X4_GAMESTATE);
    }

    /* the stats request is answered with "none" until the server acknowledges it */
    connected(&c);
    uint8_t pk[1500];
    size_t at = 0;
    n_stream = 0;
    at = message_start(9); s8(0); message_end(at);
    x4_receive(&c, 20, pk, reliable(pk, 0, 0, stream, n_stream), snd, NULL);
    n_sent = 0;
    x4_update(&c, 200, snd, NULL);
    static const uint8_t answer[9] = { 5, 0, 0, 0, 9, 0, 0, 0, 0 };
    CHECK(n_sent == 2 && sent_len[0] == 22 && sent_len[1] == 29);
    CHECK(sent[1][6] == 0 && sent[1][10] == 1 && memcmp(sent[1] + 20, answer, sizeof answer) == 0);
    x4_receive(&c, 210, pk, reliable(pk, -1, 1, NULL, 0), snd, NULL);
    n_sent = 0;
    x4_update(&c, 400, snd, NULL);
    CHECK(n_sent == 2 && sent_len[1] == 20 && sent[1][6] == 0xff);
    x4_update(&c, 400 + X4_DEAD_MS, snd, NULL);
    CHECK(c.state == X4_FAILED);

    /* a server that asks for authentication is not answered at all */
    connected(&c);
    n_stream = 0;
    at = message_start(8); s32(0xffffffffu); message_end(at);
    at = message_start(9); s8(0); message_end(at);
    n_sent = 0;
    x4_receive(&c, 20, pk, reliable(pk, 0, 0, stream, n_stream), snd, NULL);
    x4_update(&c, 200, snd, NULL);
    CHECK(c.state == X4_FAILED && strstr(c.error, "AUTHENTICATION") && n_sent == 0);

    /* refusals and the full-server queue */
    x4_begin(&c, 1, QPORT, "a", 0, snd, NULL);
    x4_receive(&c, 5, pk, oob(pk, "error\nThis server has set a join-password\n^1Invalid Password\n"), snd, NULL);
    CHECK(c.state == X4_FAILED && strncmp(c.error, "This server has set", 19) == 0);
    x4_begin(&c, 1, QPORT, "a", 0, snd, NULL);
    x4_receive(&c, 5, pk, oob(pk, "print\nServer is full. 0 players wait before you."), snd, NULL);
    CHECK(c.state == X4_CONNECTING);
    x4_update(&c, X4_CONNECT_MS, snd, NULL);
    CHECK(c.state == X4_FAILED && strncmp(c.error, "Server is full", 14) == 0);

    /* broken streams and truncated packets end in failure or are ignored, never out of bounds */
    make_stream();
    stream[n_stream - 17] = 3;   /* no end operation */
    connected(&c);
    feed(&c, 64);
    CHECK(c.state == X4_FAILED);
    connected(&c);
    n_stream = 0;
    s32(0x7fffffffu); s32(1);
    x4_receive(&c, 20, pk, reliable(pk, 0, 0, stream, n_stream), snd, NULL);
    CHECK(c.state == X4_FAILED);
    make_stream();
    for (size_t body = 4; body < 120; body++) {   /* the game state message cut short */
        make_stream();
        const size_t head = 12 + 9;               /* the two messages before it */
        put32(stream + head, (uint32_t)body);
        n_stream = head + 4 + body;
        connected(&c);
        feed(&c, 33);
        CHECK(c.state == X4_FAILED);
    }
    make_stream();
    connected(&c);
    const size_t whole = reliable(pk, 0, 0, stream, 100);
    for (size_t cut = 0; cut < whole; cut++) {
        uint8_t copy[200];
        memcpy(copy, pk, cut);
        x4_receive(&c, 20, copy, cut, snd, NULL);
    }
    CHECK(c.state == X4_LOADING);

    printf("cod4x: %s\nRESULT: %s\n", fails ? "FAIL" : "PASS", fails ? "FAIL" : "PASS");
    return fails != 0;
}
