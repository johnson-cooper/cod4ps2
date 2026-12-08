/* CoD4PS2 - joining a CoD4x server that runs with sv_noauth 1: the connect request, the reliable channel, the game
 * state, then the server's messages (server commands) and a proper disconnect.
 * A server that asks for authentication is left alone: this client does not answer that request.
 * The wire layout was read in the CoD4x server sources as a reference and checked against a private server; no CoD4x
 * code is taken from it. Portable C99, no allocation (tests/network/test_cod4x.c).
 * With x4_play it also enters the match: user commands go out and snapshots are decoded (network/x4game.h). A server with
 * sv_pure 1 wants checksums of the client's game files first; this client has none to give and stays out of the match.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_COD4X_H
#define COD4PS2_COD4X_H

#include <stddef.h>
#include <stdint.h>

#include "network/conn.h"
#include "network/huffman.h"
#include "network/x4game.h"

#define X4_RETRY_MS 2000u         /* resend the connect request this often */
#define X4_CONNECT_MS 10000u      /* give up on the connect request after this long */
#define X4_DEAD_MS 15000u         /* no datagram for this long while loading */
#define X4_LOAD_MS 60000u         /* the whole game state must have arrived by then */
#define X4_ACK_MS 100u            /* X4_LIVE: acknowledge the server's messages this often */
#define X4_FRAGMENT 1300u         /* a netchan fragment of this size is followed by another */
#define X4_MESSAGE_BYTES 16384u   /* longest netchan message in the match; the rest of the buffer keeps snapshots */
#define X4_COMMAND_MAX 1024u      /* the longest server command, with its end */
#define X4_MOVE_MS 33u            /* in the match: repeat the user command when there is no new one for this long */
#define X4_STRING_MAX 128u        /* configstrings are passed on cut to this */
#define X4_STATS_BYTES 8192u      /* the block of player stats a server takes */
#define X4_STATS_ROOM (X4_STATS_BYTES + 16u)   /* what x4_stats sets aside at the end of x4_enable's buffer */
#define X4_PIECE 1024u            /* of our reliable message, this much a datagram */

/* X4_GAMESTATE: the game state is in and that is the end (no compression table). X4_LIVE: it is in and the server's
 * messages are being read. */
typedef enum { X4_IDLE = 0, X4_CONNECTING, X4_LOADING, X4_GAMESTATE, X4_LIVE, X4_FAILED } X4State;

/* What is kept of the game state. The strings are the server's, cut to fit and without colour codes. */
typedef struct {
    uint32_t configstrings;   /* how many the server sent */
    uint32_t nonempty;        /* of those, how many are not "" */
    uint32_t rest_bytes;      /* entity baselines and client names, not decoded yet */
    int32_t command_sequence, config_sequence, client_num, checksum_feed;
    int32_t server_id;        /* sv_serverid of the system info */
    int32_t max_clients;
    int pure;                 /* sv_pure: the server will not let this client into the match */
    char hostname[40], map[24], gametype[8];
} X4Gamestate;

typedef struct {
    X4State state;
    char error[64];           /* X4_FAILED: why */
    X4Gamestate gs;           /* complete in X4_GAMESTATE and X4_LIVE */
    uint32_t messages;        /* netchan messages read */
    uint32_t commands;        /* server commands taken */
    uint32_t unread;          /* netchan messages that held something not understood */
    uint32_t bytes_in;        /* reliable bytes taken so far */
    int baselines_ok;         /* the entity baselines of the level were all read */
    /* optional: every configstring of the game state, and every server command */
    void (*on_string)(void *ctx, int index, const char *text);
    void (*on_command)(void *ctx, const char *text);
    void *on_ctx;

    /* private */
    int32_t challenge;
    uint16_t qport;
    char name[32];
    uint32_t start_ms, progress_ms, recv_ms, connect_ms, send_ms;
    uint32_t sent_cmd;         /* the user command last sent (Session.next_cmd) */
    uint32_t out_seq;
    int32_t rx_next;
    int stats_pending, ack_due;
    uint32_t stats_ms;
    uint32_t stats_len, stats_off;   /* our stats message at the end of frag, and how much of it the server has */
    int32_t (*stat)(void *ctx, int index);
    void *stat_ctx;
    int32_t tx_seq;           /* our reliable messages the server has acknowledged */
    const Huff *huff;
    uint8_t *frag;
    uint32_t frag_cap, frag_len, frag_seq, in_seq;
    uint32_t msg_cap;          /* how much of frag a netchan message may take */
    int32_t config_ack, command_ack, client_ack;
    char command[X4_COMMAND_MAX];   /* the newest server command: it scrambles what we send */
    X4Game *game;             /* NULL: stay out of the match */
    char own[2][SESSION_CMD_MAX];   /* our last command and the one before: the server scrambles with them */
    int32_t own_seq;
    int in_flight;
    uint32_t rest_len;
    char text[X4_STRING_MAX];
    uint8_t phase, hold[10];
    uint32_t have, body_left, cs_left, tail_at;
    int32_t cs_index;
    uint32_t cs_len;
    uint8_t tail[17];
    char key[24], val[64];
    uint8_t klen, vlen, in_value;
} Cod4x;

/* Starts after the server's challengeResponse (OobMsg.xproto): sends the connect request. */
void x4_begin(Cod4x *c, int32_t challenge, uint16_t qport, const char *name, uint32_t now_ms, ConnSend send, void *ctx);
/* Lets the join go on past the game state: the compression table and a buffer for message fragments, both of which must
 * outlive the join. Call after x4_begin. Without it, or with huff NULL, the join ends at X4_GAMESTATE. */
void x4_enable(Cod4x *c, const Huff *huff, uint8_t *buf, uint32_t cap);
/* The player's stats (class setups, rank...), sent when the server asks; without them the stock game scripts remove a
 * player from the match. stat returns the value of one numbered stat. Call after x4_enable. */
void x4_stats(Cod4x *c, int32_t (*stat)(void *ctx, int index), void *ctx);
/* Lets the join go on into the match: g (x4_game_init) takes what is decoded and its session holds the user commands
 * (session_push_cmd) and the commands for the server (session_command) to send. Call after x4_enable. */
void x4_play(Cod4x *c, X4Game *g);
/* Tells the server we are leaving, so that it frees the slot at once. Sends only from X4_LIVE; the state ends X4_IDLE. */
void x4_disconnect(Cod4x *c, ConnSend send, void *ctx);
/* Resends, keep-alives and timeouts; call once per frame. Sends nothing in X4_GAMESTATE or X4_FAILED. */
void x4_update(Cod4x *c, uint32_t now_ms, ConnSend send, void *ctx);
/* Feeds one datagram from the server. */
void x4_receive(Cod4x *c, uint32_t now_ms, const uint8_t *pkt, size_t len, ConnSend send, void *ctx);

#endif
