/* See cod4x.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/cod4x.h"

#include <stdio.h>
#include <string.h>

#include "network/aes128.h"
#include "network/oob.h"

#define RELIABLE_MARK 0xfffffff0u   /* in place of a netchan sequence number */
#define RELIABLE_HEAD 16u           /* mark, qport, fragment, acknowledge, flags, selective-ack count */
#define WINDOW 20u
#define MESSAGE_MAX 0x40000         /* longest reliable message taken */
#define SEND_MS 100u

/* operations in a netchan message */
#define SVC_NOP 0
#define SVC_SERVERCOMMAND 4
#define SVC_SNAPSHOT 6
#define SVC_EOF 7
#define SVC_CONFIGCLIENT 11
/* client message: 3 bits of operation, then 3 more bits (in the same byte) for the one after it */
#define CLC_COMMAND 2u
#define CLC_END 3u

/* reliable message numbers */
#define CMD_GAMESTATE 1
#define CMD_AUTHORIZE 8
#define CMD_STATS 9
/* operations inside the game state */
#define OP_GAMESTATE 1
#define OP_CONFIGSTRING 2
#define OP_END 7

enum { P_HEAD = 0, P_SKIP, P_STATE_HEAD, P_INDEX, P_STRING, P_REST };

static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

static void fail(Cod4x *c, const char *why)
{
    if (c->state == X4_FAILED) return;
    c->state = X4_FAILED;
    snprintf(c->error, sizeof c->error, "%s", why);
}

/* Server text as shown: printable characters, the ^0..^9 colour codes dropped. */
static void clean(char *out, size_t cap, const char *s, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len && s[i] && n + 1 < cap; i++) {
        if (s[i] == '^' && i + 1 < len && s[i + 1] >= '0' && s[i + 1] <= '9') { i++; continue; }
        if (s[i] >= 32 && s[i] < 127) out[n++] = s[i];
    }
    out[n] = 0;
}

/* ---- sending ---- */

static void send_connect(Cod4x *c, uint32_t now, ConnSend send, void *ctx)
{
    uint8_t b[256];
    memset(b, 0xff, 4);
    const int n = snprintf((char *)b + 4, sizeof b - 4, "connect \"\\protocol\\21\\challenge\\%ld\\qport\\%u\\name\\%s\\xver\\CoD4PS2\\rate\\25000\\snaps\\20\"",
                           (long)c->challenge, (unsigned)c->qport, c->name);
    if (n > 0 && (size_t)n < sizeof b - 4) send(ctx, b, (size_t)n + 4u);
    c->connect_ms = now;
}

/* A netchan packet that carries nothing. Its server id of 0 is not this level's, which asks for the game state. */
static void send_idle(Cod4x *c, ConnSend send, void *ctx)
{
    uint8_t b[22];
    memset(b, 0, sizeof b);
    put32(b, ++c->out_seq);
    put16(b + 4, c->qport);
    send(ctx, b, sizeof b);
}

/* The stats message, at the end of the buffer: [length][command][2: wrapped][size][the block]. The block is a checksum
 * word the server does not look at, a byte for each stat below 2000 and a word for each from there; it is wrapped in
 * AES-128 CBC with the challenge as the key, which is how a CoD4x server reads it. */
static void build_stats(Cod4x *c)
{
    static const uint8_t first_vector[16] = { 0x4f, 0x11, 0x62, 0xeb, 0x44, 0x61, 0x99, 0x66, 0xa4, 0xcf, 0x41, 0x73, 0x99, 0x12, 0x55, 0xb9 };
    uint8_t *m = c->frag + c->frag_cap;
    put32(m, 4u + 1u + 4u + X4_STATS_BYTES);
    put32(m + 4, CMD_STATS);
    m[8] = 2;
    put32(m + 9, X4_STATS_BYTES);
    uint8_t *block = m + 13;
    memset(block, 0, X4_STATS_BYTES);
    for (int i = 0; i < 2000; i++) block[4 + i] = (uint8_t)c->stat(c->stat_ctx, i);
    for (int i = 2000; i < 3547; i++) put32(block + 2004 + 4 * (i - 2000), (uint32_t)c->stat(c->stat_ctx, i));
    uint8_t key[16];
    for (int i = 0; i < 4; i++) put32(key + 4 * i, (uint32_t)c->challenge);
    Aes128 aes;
    aes128_init(&aes, key);
    const uint8_t *chain = first_vector;
    for (uint32_t at = 0; at < X4_STATS_BYTES; at += 16u) {
        for (int k = 0; k < 16; k++) block[at + k] ^= chain[k];
        aes128_encrypt(&aes, block + at);
        chain = block + at;
    }
    c->stats_len = 13u + X4_STATS_BYTES;
}

void x4_stats(Cod4x *c, int32_t (*stat)(void *ctx, int index), void *ctx)
{
    if (!c->huff || c->frag_cap < X4_STATS_ROOM + X4_FRAGMENT + 100u) return;
    c->frag_cap -= X4_STATS_ROOM;
    c->msg_cap = c->frag_cap;
    c->stat = stat;
    c->stat_ctx = ctx;
}

/* The reliable channel: always our acknowledgement, and our one message (the stats, or that we have none) until the
 * server has it, a piece at a time. */
static void send_reliable(Cod4x *c, ConnSend send, void *ctx)
{
    static const uint8_t no_stats[9] = { 5, 0, 0, 0, CMD_STATS, 0, 0, 0, 0 };   /* length, command, "none" */
    const int with_data = c->stats_pending;
    const uint8_t *data = no_stats;
    uint32_t size = sizeof no_stats;
    if (c->stats_len) {
        data = c->frag + c->frag_cap + c->stats_off;
        size = c->stats_len - c->stats_off > X4_PIECE ? X4_PIECE : c->stats_len - c->stats_off;
    }
    uint8_t b[RELIABLE_HEAD + 4 + X4_PIECE];
    put32(b, RELIABLE_MARK);
    put16(b + 4, c->qport);
    put32(b + 6, with_data ? (uint32_t)c->tx_seq : 0xffffffffu);   /* fragment number, or -1 for an acknowledgement alone */
    put32(b + 10, (uint32_t)c->rx_next);
    b[14] = 0;   /* flags */
    b[15] = 0;   /* no selective acknowledgements */
    put16(b + 16, WINDOW);
    put16(b + 18, with_data ? size : 0u);
    if (with_data) memcpy(b + 20, data, size);
    send(ctx, b, RELIABLE_HEAD + 4u + (with_data ? size : 0u));
    c->ack_due = 0;
}

void x4_begin(Cod4x *c, int32_t challenge, uint16_t qport, const char *name, uint32_t now, ConnSend send, void *ctx)
{
    memset(c, 0, sizeof *c);
    c->state = X4_CONNECTING;
    c->challenge = challenge;
    c->qport = qport;
    size_t n = 0;
    for (const char *s = name ? name : ""; *s && n + 1 < sizeof c->name; s++)
        if (*s != '"' && *s != 92 && *s != '\n' && *s != '\r') c->name[n++] = *s;
    if (!n) memcpy(c->name, "player", 7);
    c->start_ms = c->progress_ms = c->recv_ms = now;
    send_connect(c, now, send, ctx);
}

/* A netchan message of ours: what we have received, then the compressed and scrambled operations. */
static void send_client(Cod4x *c, const uint8_t *ops, uint32_t n, ConnSend send, void *ctx)
{
    uint8_t b[22 + 384];
    put32(b, ++c->out_seq);
    put16(b + 4, c->qport);
    put32(b + 6, (uint32_t)c->gs.server_id);
    put32(b + 10, c->in_seq);
    put32(b + 14, (uint32_t)c->command_ack);
    put32(b + 18, (uint32_t)c->config_ack);
    const uint32_t m = huff_encode(c->huff, ops, n, b + 22, sizeof b - 22);
    uint8_t key = (uint8_t)((uint32_t)c->challenge ^ (uint32_t)c->gs.server_id ^ c->in_seq);
    const uint8_t *s = (const uint8_t *)c->command;   /* the command we say we have; the server uses its own copy */
    for (uint32_t i = 0, j = 0; i < m; i++, j++) {
        if (!s[j]) j = 0;
        key ^= (uint8_t)(s[j] << (i & 1u));
        b[22 + i] ^= key;
    }
    send(ctx, b, 22u + m);
}

void x4_enable(Cod4x *c, const Huff *huff, uint8_t *buf, uint32_t cap)
{
    c->huff = buf && cap >= X4_FRAGMENT + 100u ? huff : NULL;
    c->frag = buf;
    c->frag_cap = cap;
    c->msg_cap = cap;
}

void x4_play(Cod4x *c, X4Game *g) { c->game = g; }

static void put_command(X4Out *o, int32_t sequence, const char *text)
{
    x4_put_bits(o, CLC_COMMAND, 3);
    x4_put32(o, (uint32_t)sequence);
    for (const char *p = text;; p++) {
        x4_put8(o, (uint8_t)*p);
        if (!*p) break;
    }
}

/* One message of the match: the command waiting for the server, if any, then the movement (or the end). */
static void send_match(Cod4x *c, ConnSend send, void *ctx)
{
    uint8_t ops[160];
    X4Out o;
    x4_out_init(&o, ops, sizeof ops);
    Session *s = c->game ? c->game->session : NULL;
    if (s && (c->in_flight || s->out_pending)) {
        if (!c->in_flight) {   /* one at a time, so that the server's scrambling key is always one of two we hold */
            memcpy(c->own[1], c->own[0], sizeof c->own[0]);
            x4_game_outgoing(c->game, s->out_cmd[0], c->own[0]);
            c->own_seq++;
            c->in_flight = 1;
        }
        put_command(&o, c->own_seq, c->own[0]);
    }
    if (s && !c->gs.pure) {
        UserCmd idle;
        memset(&idle, 0, sizeof idle);
        const uint32_t key = (uint32_t)c->gs.checksum_feed ^ c->in_seq ^ x4_command_hash(c->command);
        x4_game_move(&o, c->game, key, c->in_seq, s->n_cmds ? &s->cmds[s->n_cmds - 1u] : &idle);
    } else x4_put_bits(&o, CLC_END, 3);
    if (!o.bad) send_client(c, ops, o.n, send, ctx);
}

/* The server has taken the command we were sending. */
static void command_taken(Cod4x *c)
{
    Session *s = c->game ? c->game->session : NULL;
    c->in_flight = 0;
    if (!s || !s->out_pending) return;
    memmove(&s->out_cmd[0], &s->out_cmd[1], sizeof s->out_cmd[0] * (s->out_pending - 1u));
    s->out_pending--;
    s->out_acked++;
}

void x4_disconnect(Cod4x *c, ConnSend send, void *ctx)
{
    if (c->state == X4_LIVE) {
        uint8_t ops[32];
        X4Out o;
        x4_out_init(&o, ops, sizeof ops);
        put_command(&o, c->own_seq + 1, "disconnect");
        x4_put_bits(&o, CLC_END, 3);
        for (int i = 0; i < 3; i++) send_client(c, ops, o.n, send, ctx);   /* the server takes it once */
    }
    c->state = X4_IDLE;
}

void x4_update(Cod4x *c, uint32_t now, ConnSend send, void *ctx)
{
    if (c->state == X4_CONNECTING) {
        if (now - c->start_ms >= X4_CONNECT_MS) { if (!c->error[0]) snprintf(c->error, sizeof c->error, "NO ANSWER TO THE CONNECT REQUEST"); c->state = X4_FAILED; }
        else if (now - c->connect_ms >= X4_RETRY_MS) send_connect(c, now, send, ctx);
        return;
    }
    if (c->state != X4_LOADING && c->state != X4_LIVE) return;
    if (now - c->recv_ms >= X4_DEAD_MS) { fail(c, "SERVER STOPPED RESPONDING"); return; }
    if (c->state == X4_LIVE) {
        const int moving = c->game && !c->gs.pure;
        const uint32_t newest = moving ? c->game->session->next_cmd : 0u;
        /* a new user command goes at once; without one, the last is repeated now and then */
        if (c->in_seq && (newest != c->sent_cmd || now - c->send_ms >= (moving ? X4_MOVE_MS : X4_ACK_MS))) {
            c->send_ms = now;
            c->sent_cmd = newest;
            send_match(c, send, ctx);
        }
        if (c->ack_due || (c->stats_pending && now - c->stats_ms >= SEND_MS)) { c->stats_ms = now; send_reliable(c, send, ctx); }
        return;
    }
    if (now - c->progress_ms >= X4_LOAD_MS) { fail(c, "NO GAME STATE FROM THE SERVER"); return; }
    if (now - c->send_ms >= SEND_MS) {
        c->send_ms = now;
        send_idle(c, send, ctx);
        send_reliable(c, send, ctx);
    } else if (c->ack_due) send_reliable(c, send, ctx);
}

/* ---- the reliable stream: a run of [i32 length][i32 command][body], cut into fragments anywhere ---- */

static void info_pair(Cod4x *c)
{
    c->key[c->klen] = 0;
    X4Gamestate *g = &c->gs;
    if (c->cs_index == 0) {   /* server info */
        if (strcmp(c->key, "sv_hostname") == 0) clean(g->hostname, sizeof g->hostname, c->val, c->vlen);
        else if (strcmp(c->key, "mapname") == 0) clean(g->map, sizeof g->map, c->val, c->vlen);
        else if (strcmp(c->key, "g_gametype") == 0) clean(g->gametype, sizeof g->gametype, c->val, c->vlen);
    }
    if (strcmp(c->key, "sv_pure") == 0) g->pure = c->vlen && c->val[0] != '0';
    if ((c->cs_index == 0 && strcmp(c->key, "sv_maxclients") == 0) || (c->cs_index == 1 && strcmp(c->key, "sv_serverid") == 0)) {
        uint32_t v = 0;
        int i = c->vlen && c->val[0] == '-';
        const int negative = i;
        for (; i < c->vlen && c->val[i] >= '0' && c->val[i] <= '9'; i++) v = v * 10u + (uint32_t)(c->val[i] - '0');
        if (negative) v = 0u - v;
        if (c->cs_index == 0) g->max_clients = (int32_t)v;
        else g->server_id = (int32_t)v;
    }
}

/* One character of configstring 0 or 1 (backslash-separated keys and values); 0 ends the string. */
static void info_char(Cod4x *c, uint8_t ch)
{
    if (ch == 92 || ch == 0) {
        if (c->in_value) { info_pair(c); c->in_value = 0; c->klen = c->vlen = 0; }
        else if (c->klen) { c->in_value = 1; c->vlen = 0; }
        return;
    }
    if (c->in_value) { if (c->vlen < sizeof c->val) c->val[c->vlen++] = (char)ch; }
    else if (c->klen + 1u < sizeof c->key) c->key[c->klen++] = (char)ch;
}

static void next_configstring(Cod4x *c)
{
    c->have = 0;
    c->phase = c->cs_left ? P_INDEX : P_REST;
}

static void message_head(Cod4x *c)
{
    const int32_t length = (int32_t)get32(c->hold);
    const int32_t command = (int32_t)get32(c->hold + 4);
    c->have = 0;
    if (length < 4 || length > MESSAGE_MAX) { fail(c, "BAD MESSAGE FROM THE SERVER"); return; }
    c->body_left = (uint32_t)length - 4u;
    c->phase = P_SKIP;
    if (command == CMD_AUTHORIZE) fail(c, "SERVER REQUIRES AUTHENTICATION");
    else if (command == CMD_STATS) {
        if (!c->stats_pending) {
            c->stats_len = c->stats_off = 0;
            if (c->stat) build_stats(c);
            c->stats_pending = 1;
        }
        c->ack_due = 1;
    }
    else if (command == CMD_GAMESTATE) {   /* the first one, or a new level's */
        c->state = X4_LOADING;
        memset(&c->gs, 0, sizeof c->gs);
        c->tail_at = 0;
        c->rest_len = 0;
        c->frag_len = 0;
        c->msg_cap = c->frag_cap;   /* the whole buffer takes the new game state */
        c->baselines_ok = 0;
        if (c->game) x4_game_level(c->game);
        c->phase = P_STATE_HEAD;
    }
    if (!c->body_left) {
        if (c->phase == P_STATE_HEAD) fail(c, "BAD GAME STATE");
        c->phase = P_HEAD;
    }
}

/* The game state ends with the end operation and four numbers; what lies between the strings and them is not decoded. */
static void game_state_end(Cod4x *c)
{
    uint8_t t[sizeof c->tail];
    if (c->phase != P_REST || c->tail_at < sizeof t) { fail(c, "BAD GAME STATE"); return; }
    for (unsigned i = 0; i < sizeof t; i++) t[i] = c->tail[(c->tail_at + i) % sizeof t];
    if (t[0] != OP_END || get32(t + 13) != 0u) { fail(c, "BAD GAME STATE"); return; }
    c->gs.config_sequence = (int32_t)get32(t + 1);
    c->gs.client_num = (int32_t)get32(t + 5);
    c->gs.checksum_feed = (int32_t)get32(t + 9);
    c->gs.rest_bytes = c->tail_at - (uint32_t)sizeof t;
    c->config_ack = c->gs.config_sequence;
    /* between the strings and the four numbers: the baselines and client names, with the end operation */
    if (c->game && c->frag && c->rest_len == c->tail_at) c->baselines_ok = x4_game_baselines(c->game, c->frag, c->rest_len - 16u);
    if (c->game) {
        c->game->session->server_id = c->gs.server_id;
        c->game->session->have_server_id = 1;
        c->game->session->client_num = (uint32_t)c->gs.client_num;
        snprintf(c->game->session->map_name, sizeof c->game->session->map_name, "%s", c->gs.map);
        c->game->session->map_seq++;
        /* in the match a message needs little of the buffer: the rest remembers snapshots (4-byte aligned) */
        if (c->frag && c->frag_cap >= X4_MESSAGE_BYTES + 8192u && !((uintptr_t)c->frag & 3u)) {
            c->msg_cap = X4_MESSAGE_BYTES;
            x4_game_history(c->game, (uint32_t *)(void *)(c->frag + X4_MESSAGE_BYTES), (c->frag_cap - X4_MESSAGE_BYTES) / 4u);
        }
    }
    c->state = c->huff ? X4_LIVE : X4_GAMESTATE;
}

static void stream_byte(Cod4x *c, uint8_t ch)
{
    if (c->phase == P_HEAD) {
        c->hold[c->have++] = ch;
        if (c->have == 8) message_head(c);
        return;
    }
    c->body_left--;
    switch (c->phase) {
    case P_STATE_HEAD:   /* operation, command sequence, operation, configstring count */
        c->hold[c->have++] = ch;
        if (c->have < 10) break;
        if (c->hold[0] != OP_GAMESTATE || c->hold[5] != OP_CONFIGSTRING || get32(c->hold + 6) > 0x10000u) { fail(c, "BAD GAME STATE"); break; }
        c->gs.command_sequence = (int32_t)get32(c->hold + 1);
        c->cs_left = get32(c->hold + 6);
        next_configstring(c);
        break;
    case P_INDEX:
        c->hold[c->have++] = ch;
        if (c->have < 4) break;
        c->cs_index = (int32_t)get32(c->hold);
        if (c->cs_index < 0 || c->cs_index > 0xffff) { fail(c, "BAD GAME STATE"); break; }
        c->cs_len = 0;
        c->klen = c->vlen = c->in_value = 0;
        c->phase = P_STRING;
        break;
    case P_STRING:
        if (c->cs_index <= 1) info_char(c, ch);
        if (c->cs_index == X4_CS_WEAPONS && c->game) x4_game_weapon_char(c->game, ch);
        if (ch) {
            if (c->cs_len + 1u < sizeof c->text) c->text[c->cs_len] = (char)ch;
            c->cs_len++;
            break;
        }
        c->text[c->cs_len + 1u < sizeof c->text ? c->cs_len : sizeof c->text - 1u] = 0;
        if (c->game) x4_game_string(c->game, c->cs_index, c->text);
        if (c->on_string) c->on_string(c->on_ctx, c->cs_index, c->text);
        c->gs.configstrings++;
        if (c->cs_len) c->gs.nonempty++;
        c->cs_left--;
        next_configstring(c);
        break;
    case P_REST:
        c->tail[c->tail_at++ % sizeof c->tail] = ch;
        if (c->game && c->frag && c->rest_len < c->frag_cap) c->frag[c->rest_len++] = ch;
        break;
    default:
        break;
    }
    if (!c->body_left && c->state != X4_FAILED) {
        if (c->phase != P_SKIP) game_state_end(c);
        c->phase = P_HEAD;
        c->have = 0;
    }
}

/* ---- netchan messages: compressed operations ---- */

/* A zero-ended string; out may be NULL. One that does not fit is an error. */
static void read_string(X4Msg *m, char *out, size_t cap)
{
    for (size_t n = 0;; n++) {
        const uint32_t ch = x4_read8(m);
        if (out) {
            if (n >= cap) { m->bad = 1; out[cap - 1] = 0; return; }
            out[n] = (char)ch;
        }
        if (!ch || m->bad) return;
    }
}

/* The text of a command such as w "reason": what follows the letter, without the quotes round it. */
static void command_text(char *out, size_t cap, const char *s)
{
    s += s[0] && s[1] == ' ' ? 2 : 0;
    size_t n = strlen(s);
    if (n && s[0] == '"') {
        s++;
        n--;
        const char *close = strchr(s, '"');
        if (close) n = (size_t)(close - s);
    }
    clean(out, cap, s, n);
}

static void server_command(Cod4x *c, int32_t sequence, const char *s)
{
    if (sequence <= c->command_ack) return;   /* sent again until our acknowledgement arrives */
    c->command_ack = sequence;
    memcpy(c->command, s, strlen(s) + 1u);
    c->commands++;
    if (c->game) x4_game_command(c->game, s);
    if (c->on_command) c->on_command(c->on_ctx, s);
    if (s[0] == 'w' && s[1] == ' ') {         /* we are being dropped; the reason follows */
        char why[48], line[64];
        command_text(why, sizeof why, s);
        snprintf(line, sizeof line, "DROPPED: %s", why);
        fail(c, line);
    }
}

static void read_operations(Cod4x *c, const uint8_t *data, uint32_t len)
{
    X4Msg m;
    x4_msg_init(&m, c->huff, data, len);
    char text[X4_COMMAND_MAX];
    while (c->state == X4_LIVE) {
        const uint32_t op = x4_read8(&m);
        if (m.bad) break;
        if (op == SVC_EOF) return;
        if (op == SVC_NOP) continue;
        if (op == SVC_SERVERCOMMAND) {
            const int32_t sequence = (int32_t)x4_read32(&m);
            read_string(&m, text, sizeof text);
            if (m.bad) break;
            server_command(c, sequence, text);
        } else if (op == SVC_CONFIGCLIENT) {   /* a player's name and clan tag changed */
            const int32_t number = (int32_t)x4_read32(&m);
            const uint32_t client = x4_read8(&m);
            read_string(&m, text, sizeof text);
            if (c->game && !m.bad) x4_game_name(c->game, client, text);
            read_string(&m, NULL, 0);
            if (m.bad) break;
            if (number > c->config_ack) c->config_ack = number;
        } else if (op == SVC_SNAPSHOT && c->game) {
            if (!x4_game_snapshot(c->game, &m, c->in_seq)) break;
        } else break;
    }
    if (c->state == X4_LIVE) c->unread++;
}

/* [i32 sequence][i32 fragment start, u16 length: only when the sequence's top bit is set][data]. The data of a whole
 * message is [i32 our last command the server has][the scrambled, compressed operations]. */
static void netchan_message(Cod4x *c, const uint8_t *pkt, size_t len)
{
    if (len < 4u) return;
    const uint32_t word = get32(pkt), sequence = word & 0x7fffffffu;
    if (sequence <= c->in_seq) return;
    uint32_t n;
    if (word & 0x80000000u) {
        if (len < 10u) return;
        const uint32_t start = get32(pkt + 4), size = get16(pkt + 8);
        if (size > len - 10u) return;
        if (sequence != c->frag_seq) { c->frag_seq = sequence; c->frag_len = 0; }
        if (start != c->frag_len || size > c->msg_cap - c->frag_len) return;
        memcpy(c->frag + c->frag_len, pkt + 10, size);
        c->frag_len += size;
        if (size == X4_FRAGMENT) return;
        n = c->frag_len;
        c->frag_len = 0;
    } else {
        n = (uint32_t)len - 4u;
        if (n > c->msg_cap) return;
        memcpy(c->frag, pkt + 4, n);
        c->frag_len = 0;
    }
    c->in_seq = sequence;
    c->messages++;
    if (n < 4u) return;
    c->client_ack = (int32_t)get32(c->frag);
    /* scrambled with the last command of ours the server has: none, our newest or the one before */
    const char *mine = "";
    if (c->client_ack == c->own_seq && c->own_seq) mine = c->own[0];
    else if (c->client_ack == c->own_seq - 1 && c->client_ack) mine = c->own[1];
    else if (c->client_ack != 0) { c->unread++; return; }
    if (c->in_flight && c->client_ack == c->own_seq) command_taken(c);
    uint8_t key = (uint8_t)((uint32_t)c->challenge ^ sequence);
    for (uint32_t i = 4, j = 0; i < n; i++, j++) {
        if (mine[0]) {
            if (!mine[j]) j = 0;
            key ^= (uint8_t)((uint8_t)mine[j] << ((i - 4u) & 1u));
        }
        c->frag[i] ^= key;
    }
    read_operations(c, c->frag + 4, n - 4u);
}

/* ---- receiving ---- */

static int starts(const uint8_t *p, size_t n, const char *word)
{
    const size_t w = strlen(word);
    return n >= w && memcmp(p, word, w) == 0;
}

static void out_of_band(Cod4x *c, uint32_t now, const uint8_t *p, size_t n)
{
    if (starts(p, n, "connectResponse")) {
        if (c->state == X4_CONNECTING) { c->state = X4_LOADING; c->progress_ms = c->recv_ms = now; c->error[0] = 0; }
        return;
    }
    const int error = starts(p, n, "error"), print = starts(p, n, "print");
    if (error || print) {   /* "print" is the queue of a full server: keep asking, show it if we give up */
        size_t at = 5;
        while (at < n && (p[at] == ' ' || p[at] == '\n')) at++;
        if (c->state != X4_CONNECTING && c->state != X4_LOADING) return;
        clean(c->error, sizeof c->error, (const char *)p + at, n - at);
        if (error) c->state = X4_FAILED;
    } else if (starts(p, n, "disconnect") && (c->state == X4_LOADING || c->state == X4_LIVE)) fail(c, "THE SERVER CLOSED THE CONNECTION");
}

void x4_receive(Cod4x *c, uint32_t now, const uint8_t *pkt, size_t len, ConnSend send, void *ctx)
{
    if (c->state != X4_CONNECTING && c->state != X4_LOADING && c->state != X4_LIVE) return;
    if (oob_is(pkt, len)) { out_of_band(c, now, pkt + 4, len - 4); return; }
    if (len < RELIABLE_HEAD + 4u || get32(pkt) != RELIABLE_MARK) {
        c->recv_ms = now;   /* a netchan message; before the game state is in, there is nothing to read it for */
        if (c->state == X4_LIVE) netchan_message(c, pkt, len);
        return;
    }
    if (get16(pkt + 4) != c->qport) return;
    const size_t at = RELIABLE_HEAD + 4u * pkt[15];
    if (pkt[15] > 3 || len < at + 4u) return;
    const uint32_t size = get16(pkt + at + 2);
    if (size > len - at - 4u) return;
    if (c->state == X4_CONNECTING) { c->state = X4_LOADING; c->progress_ms = now; c->error[0] = 0; }   /* the connectResponse was lost */
    c->recv_ms = now;
    const int32_t fragment = (int32_t)get32(pkt + 6), acknowledged = (int32_t)get32(pkt + 10);
    if (c->stats_pending && acknowledged == c->tx_seq + 1) {
        c->tx_seq++;
        c->stats_off += X4_PIECE;
        if (c->stats_off >= c->stats_len) c->stats_pending = 0;
        else c->ack_due = 1;   /* the next piece at once */
    }
    if (fragment < 0 || fragment != c->rx_next) {   /* out of order: dropped, the server sends it again */
        if (fragment >= 0) c->ack_due = 1;
        return;
    }
    c->rx_next++;
    c->ack_due = 1;
    c->bytes_in += size;
    const X4State before = c->state;
    for (uint32_t i = 0; i < size && (c->state == X4_LOADING || c->state == X4_LIVE); i++) stream_byte(c, pkt[at + 4u + i]);
    if (before == X4_LIVE && c->state == X4_LOADING) c->progress_ms = now;   /* a new level */
    if (c->state == X4_GAMESTATE || (before != X4_LIVE && c->state == X4_LIVE))
        for (int i = 0; i < 3; i++) send_reliable(c, send, ctx);   /* the last acknowledgement; a few copies, it may be lost */
}
