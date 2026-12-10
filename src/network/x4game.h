/* CoD4PS2 - the match on a CoD4x server: the bit-level message format, snapshots, entity baselines and user commands.
 * What is decoded goes into the same Session the rest of the program draws from (network/session.h).
 * The field tables are not part of this program: netfields.tbl is made from the user's own iw3mp.exe by
 * `cod4ps2-convert netfields`. The coding rules were read in the CoD4x server sources as a reference and checked against
 * a private server; no CoD4x code is taken from them. Portable C99, no allocation (tests/network/test_x4game.c).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_X4GAME_H
#define COD4PS2_X4GAME_H

#include <stddef.h>
#include <stdint.h>

#include "network/huffman.h"
#include "network/session.h"

#define X4_FIELDS_BYTES 4200u   /* netfields.tbl is a little under this */
#define X4_TABLES 17
#define X4_CS_WEAPONS 2258
enum { X4T_CLIENT = 13, X4T_PLAYER = 14, X4T_OBJECTIVE = 15, X4T_HUD = 16 };   /* 0..12 are the entity tables */

/* The named fields netfields.tbl gives the position of, in its order (tools/asset_converter, netfields_cmd). */
enum {
    X4F_COMMAND_TIME, X4F_PM_TYPE, X4F_PM_FLAGS, X4F_WEAP_FLAGS, X4F_OTHER_FLAGS, X4F_ORIGIN, X4F_VELOCITY, X4F_SPEED,
    X4F_DELTA_ANGLES, X4F_GROUND_ENTITY, X4F_JUMP_TIME, X4F_EFLAGS, X4F_CLIENT_NUM, X4F_OFFHAND, X4F_WEAPON, X4F_WEAPON_STATE,
    X4F_ADS_FRAC, X4F_VIEWANGLES, X4F_VIEW_HEIGHT, X4F_DAMAGE_EVENT, X4F_DAMAGE_YAW, X4F_DAMAGE_PITCH, X4F_DAMAGE_COUNT,
    X4F_WEAPONS, X4F_SPRINT_UP, X4F_SPRINT_DELAY, X4F_SPRINT_START, X4F_SPRINT_END, X4F_SPRINT_MAX, X4F_SPEED_SCALE, X4F_PERKS,
    X4F_SLOT_TYPE, X4F_SLOT_PARAM, X4F_LEAN,
    X4F_E_TYPE, X4F_E_FLAGS, X4F_E_ORIGIN, X4F_E_VELOCITY, X4F_E_YAW, X4F_E_INDEX, X4F_E_CLIENT, X4F_E_WEAPON, X4F_E_TIME2,
    X4F_E_SEQUENCE, X4F_E_PARM, X4F_E_OTHER, X4F_E_ATTACKER, X4F_E_EVENTS,
    X4F_C_TEAM, X4F_C_NAME,
    X4F_H_TYPE, X4F_H_X, X4F_H_Y, X4F_H_Z, X4F_H_SCALE, X4F_H_ALIGN_ORG, X4F_H_ALIGN_SCREEN, X4F_H_COLOR, X4F_H_LABEL,
    X4F_H_TEXT, X4F_H_VALUE, X4F_H_TIME, X4F_H_MATERIAL, X4F_H_FADE_START, X4F_H_FADE_TIME,
    X4F_BOB_CYCLE, X4F_HOLD_BREATH,   /* player state again; last so a netfields.tbl from before the sway work still loads (they read as missing) */
    X4F_COUNT
};

#define X4_NO_FIELD 0xFFFFu   /* the position of a named field the file does not have */

typedef struct {
    const uint8_t *table[X4_TABLES];   /* 4 bytes a field: u16 word position, i8 width code, u8 hint */
    uint8_t count[X4_TABLES];
    uint16_t at[X4F_COUNT];            /* word position of each named field in its structure */
} X4Fields;

/* Takes netfields.tbl, which must stay in memory. 0 if it is not that file. */
int x4_fields_load(X4Fields *f, const uint8_t *file, size_t len);

/* A message being read: whole bytes come in order, from the compressed stream or from plain memory (huff NULL); single
 * bits come from the last byte taken for bits, whatever whole bytes were read since. */
typedef struct {
    const Huff *huff;
    const uint8_t *in;
    uint32_t n, at;        /* bytes of input; how far read (bits when compressed, bytes when plain) */
    uint8_t held, left;
    int bad;
    int32_t last_entity;
} X4Msg;

void x4_msg_init(X4Msg *m, const Huff *huff, const uint8_t *in, uint32_t n);
uint32_t x4_read8(X4Msg *m);
uint32_t x4_read32(X4Msg *m);
uint32_t x4_bits(X4Msg *m, int n);

/* A message being written, the same way. */
typedef struct {
    uint8_t *out;
    uint32_t cap, n, bit_at;
    int bad;
} X4Out;

void x4_out_init(X4Out *o, uint8_t *buf, uint32_t cap);
void x4_put_bits(X4Out *o, uint32_t v, int n);
void x4_put8(X4Out *o, uint32_t v);
void x4_put32(X4Out *o, uint32_t v);

#define X4_FRAMES 32   /* snapshots that can be remembered for the server to delta against */
#define X4_OBITS 8     /* kill notices that can be in one snapshot */
#define X4_BOOMS 16    /* explosions remembered at once */
#define X4_SHOCKS 16   /* the server's shellshock names */

typedef struct { uint32_t number, at, len; } X4Frame;   /* a kept snapshot: its message, and where in hist */

typedef struct {
    const X4Fields *fields;
    Session *session;
    uint32_t *hist;          /* earlier snapshots, packed, used as a ring */
    uint32_t hist_cap, hist_head, frame_words;   /* in words; frame_words: the size of the newest */
    X4Frame frames[X4_FRAMES];
    uint32_t deltas, delta_missed;   /* snapshots read as deltas; deltas on one no longer kept */
    /* the kill notices of the snapshot being read and of the one before: each stays for several, and counts once */
    uint16_t obit[X4_OBITS], obit_before[X4_OBITS];
    uint8_t n_obit, n_obit_before;
    /* each player entity's event count when it was last seen, to hear its new shots; bit n: player n was in that snapshot */
    uint8_t event_at[SESSION_CLIENTS];
    uint32_t heard[2], heard_before[2];
    /* explosions in view: the entity and its event count, when it was first seen, and whether this snapshot has it */
    struct { uint32_t key; int32_t since; uint8_t used, seen; } boom[X4_BOOMS];
    uint8_t shock_of[X4_SHOCKS];   /* what each of the server's shellshock names looks like (Session.shock_kind) */
    uint32_t shock_index, shock_time;   /* of the newest one taken from the player state */
    uint32_t *base;          /* the entity baselines of the level, packed */
    uint32_t base_cap, base_len;   /* in words */
    uint32_t baselines;
    char menu[32][24];       /* the names of the server's menus: it opens and is answered by number */
    /* the server numbers weapons, ammo types and clip types by its own weapon list; ours follow weapons.tbl */
    const char *names;       /* weapons.nam: our weapons, one a line from number 1 */
    size_t names_len;
    const uint8_t *clip, *ammo;   /* our clip and ammo type of each of our weapons (256 entries) */
    uint8_t to_local[256], to_server[256], clip_at[256], ammo_at[256];   /* the last two: the server's type for ours */
    char word[40];
    uint32_t word_len, listed;
    uint8_t clips, ammos;
} X4Game;

void x4_game_init(X4Game *g, const X4Fields *f, Session *s, uint32_t *base, uint32_t base_words);
/* Our weapon numbering, to translate the server's by name. names and the two tables must stay in memory. Without
 * this call numbers pass through as they are. */
void x4_game_weapons(X4Game *g, const char *names, size_t len, const uint8_t *clip, const uint8_t *ammo);
/* The server's weapon list (configstring X4_CS_WEAPONS), character by character, the end included. */
void x4_game_weapon_char(X4Game *g, uint8_t ch);
/* The part of the game state after the configstrings: entity baselines and client names. 0 if it was not understood or
 * the baselines did not fit. */
int x4_game_baselines(X4Game *g, const uint8_t *data, uint32_t len);
/* Memory to keep earlier snapshots in (a few kilobytes each), or none: without it every snapshot is asked for whole. */
void x4_game_history(X4Game *g, uint32_t *words, uint32_t n);
/* Whether the snapshot of a message is still kept, so a delta on it can be asked for. */
int x4_game_has(const X4Game *g, uint32_t number);
/* One snapshot, from after its operation byte. number identifies the message that carried it. 0 if not understood. */
int x4_game_snapshot(X4Game *g, X4Msg *m, uint32_t number);
/* One entity of a snapshot: a player's new fire events go to the session's shot list (x4_game_snapshot calls this). */
void x4_game_shots(X4Game *g, uint32_t number, const uint32_t *words);
/* One entity of a snapshot at server time `time`: an explosion goes to the session's blast list while it is new
 * (x4_game_snapshot calls these; x4_game_blasts_begin once before a snapshot's entities). */
void x4_game_blasts_begin(X4Game *g);
void x4_game_blast(X4Game *g, uint32_t number, const uint32_t *words, int32_t time);
/* The player state's shellshock (flashbang, stun, concussion): a new one is counted in the session. */
void x4_game_shock(X4Game *g, const uint32_t *player_words);
/* A new game state is coming: nothing of the last level's snapshots, menus or weapon list is kept. */
void x4_game_level(X4Game *g);
/* A configstring, from the game state or a later change. */
void x4_game_string(X4Game *g, int index, const char *value);
/* A player's name, which CoD4x sends apart from the snapshots. */
void x4_game_name(X4Game *g, uint32_t client, const char *name);
/* A server command: configstring changes and menus to open reach the session, the way its own commands would. */
void x4_game_command(X4Game *g, const char *text);
/* What to ask for while the server says nothing is in hand: last (the weapon held before) if still owned, else the first
 * owned primary, else 0. A command that names no weapon keeps the player empty-handed. */
uint32_t x4_weapon_fallback(const Session *s, uint32_t last, const uint8_t primary[256]);
/* A command for the server, as sent: a menu response names the menu by number. out takes SESSION_CMD_MAX bytes. */
void x4_game_outgoing(const X4Game *g, const char *text, char *out);
/* The movement operation with one user command. key: checksum feed, message acknowledged and the hash of the server
 * command acknowledged, all xored. ack: that message, whose snapshot the next one may be a delta on. */
void x4_game_move(X4Out *o, const X4Game *g, uint32_t key, uint32_t ack, const UserCmd *cmd);
uint32_t x4_command_hash(const char *s);

#endif
