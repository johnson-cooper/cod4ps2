/* See x4game.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/x4game.h"

#include <stdio.h>
#include <string.h>

#define ENTITY_WORDS 64
#define PLAYER_WORDS 560
#define CLIENT_WORDS 28
#define HUD_WORDS 40
/* Word positions in a hud element that netfields.tbl does not name: fxBirthTime, fxDecayStartTime, fxDecayDuration. */
#define HUD_FX_BIRTH 34
#define HUD_FX_DECAY_AT 36
#define HUD_FX_DECAY_MS 37
#define OBJ_WORDS 8
#define HUD_LIST 31
#define OP_BASELINE 3
#define OP_EOF 7
#define OP_CONFIGCLIENT 11
#define END_ENTITY 1023
#define CS_MENUS 1970
#define MENUS 32

/* ---- the field tables ---- */

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }

static uint32_t table_words(int t)
{
    return t < X4T_CLIENT ? ENTITY_WORDS : t == X4T_CLIENT ? CLIENT_WORDS : t == X4T_PLAYER ? PLAYER_WORDS : t == X4T_OBJECTIVE ? OBJ_WORDS : HUD_WORDS;
}

static int name_table(int name) { return name >= X4F_BOB_CYCLE ? X4T_PLAYER : name < X4F_E_TYPE ? X4T_PLAYER : name < X4F_C_TEAM ? 0 : name < X4F_H_TYPE ? X4T_CLIENT : X4T_HUD; }

int x4_fields_load(X4Fields *f, const uint8_t *file, size_t len)
{
    memset(f, 0, sizeof *f);
    if (len < 8u || memcmp(file, "NF4T", 4) != 0 || get16(file + 4) != 1u || get16(file + 6) != X4_TABLES) return 0;
    size_t at = 8;
    for (int t = 0; t < X4_TABLES; t++) {
        if (len - at < 2u) return 0;
        const uint32_t n = get16(file + at);
        at += 2;
        if (!n || n > 255u || len - at < 4u * n) return 0;
        f->table[t] = file + at;
        f->count[t] = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++)
            if (get16(file + at + 4u * i) >= table_words(t)) return 0;
        at += 4u * n;
    }
    if (len - at < 2u) return 0;
    const uint32_t named = get16(file + at);
    if ((named != X4F_COUNT && named != X4F_BOB_CYCLE) || len - at - 2u < 2u * named) return 0;
    for (int i = 0; i < X4F_COUNT; i++) {
        if ((uint32_t)i >= named) { f->at[i] = X4_NO_FIELD; continue; }
        f->at[i] = (uint16_t)get16(file + at + 2u + 2u * (unsigned)i);
        const uint32_t span = i == X4F_WEAPONS || i == X4F_SLOT_TYPE || i == X4F_SLOT_PARAM || i == X4F_C_NAME || i == X4F_E_EVENTS ? 4u
                            : i == X4F_ORIGIN || i == X4F_VELOCITY || i == X4F_VIEWANGLES || i == X4F_DELTA_ANGLES || i == X4F_E_ORIGIN || i == X4F_E_VELOCITY ? 3u : 1u;
        if (f->at[i] + span > table_words(name_table(i))) return 0;
    }
    return 1;
}

/* ---- reading and writing ---- */

void x4_msg_init(X4Msg *m, const Huff *huff, const uint8_t *in, uint32_t n)
{
    memset(m, 0, sizeof *m);
    m->huff = huff;
    m->in = in;
    m->n = n;
    m->last_entity = -1;
}

uint32_t x4_read8(X4Msg *m)
{
    if (m->bad) return 0;
    if (m->huff) {
        const int v = huff_next(m->huff, m->in, m->n, &m->at);
        if (v >= 0) return (uint32_t)v;
    } else if (m->at < m->n) return m->in[m->at++];
    m->bad = 1;
    return 0;
}

static uint32_t read16(X4Msg *m) { const uint32_t a = x4_read8(m); return a | x4_read8(m) << 8; }
uint32_t x4_read32(X4Msg *m) { const uint32_t a = read16(m); return a | read16(m) << 16; }

static uint32_t bit(X4Msg *m)
{
    if (!m->left) { m->held = (uint8_t)x4_read8(m); m->left = 8; }
    const uint32_t v = (uint32_t)(m->held >> (8 - m->left)) & 1u;
    m->left--;
    return v;
}

uint32_t x4_bits(X4Msg *m, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= bit(m) << i;
    return v;
}

void x4_out_init(X4Out *o, uint8_t *buf, uint32_t cap)
{
    memset(o, 0, sizeof *o);
    o->out = buf;
    o->cap = cap;
}

void x4_put8(X4Out *o, uint32_t v)
{
    if (o->n >= o->cap) { o->bad = 1; return; }
    o->out[o->n++] = (uint8_t)v;
}

void x4_put32(X4Out *o, uint32_t v) { for (int i = 0; i < 32; i += 8) x4_put8(o, v >> i); }

void x4_put_bits(X4Out *o, uint32_t v, int n)
{
    for (int i = 0; i < n; i++) {
        if (!(o->bit_at & 7u)) {
            if (o->n >= o->cap) { o->bad = 1; return; }
            o->bit_at = 8u * o->n;
            o->out[o->n++] = 0;
        }
        o->out[o->bit_at >> 3] |= (uint8_t)(((v >> i) & 1u) << (o->bit_at & 7u));
        o->bit_at++;
    }
}

/* ---- one field ---- */

static float as_float(uint32_t w) { float f; memcpy(&f, &w, sizeof f); return f; }
static uint32_t as_word(float f) { uint32_t w; memcpy(&w, &f, sizeof w); return w; }
static int32_t to_int(float f) { return f > -2.0e9f && f < 2.0e9f ? (int32_t)f : 0; }

/* A float sent as a small whole number (low bits then a byte), xored with the old one's. */
static uint32_t small_float(X4Msg *m, int low, uint32_t from)
{
    const uint32_t half = 1u << (low + 7);
    const uint32_t b = x4_bits(m, low);
    const uint32_t v = ((x4_read8(m) << low) + b) ^ ((uint32_t)to_int(as_float(from)) + half);
    return as_word((float)(int32_t)(v - half));
}

static float angle16(X4Msg *m) { return (float)(int16_t)read16(m) * (360.0f / 65536.0f); }

static uint32_t read_value(X4Msg *m, int32_t time, int bits, uint32_t from)
{
    switch (bits) {
    case 0:    /* float: zero, a small whole number, or in full */
        if (!bit(m)) return bit(m) << 31;
        if (!bit(m)) return small_float(m, 5, from);
        return x4_read32(m) ^ from;
    case -89:
        if (!bit(m)) return small_float(m, 5, from);
        return x4_read32(m) ^ from;
    case -99:
        if (!bit(m)) return 0;
        if (!bit(m)) return small_float(m, 4, from);
        return x4_read32(m) ^ from;
    case -88:
        return x4_read32(m) ^ from;
    case -100:
        if (!bit(m)) return 0;
        return as_word(angle16(m));
    case -87:
        return as_word(angle16(m));
    case -86:
        return as_word((float)x4_bits(m, 5) / 10.0f + 1.4f);
    case -98: {   /* entity flags: all 24 bits, or the one that flipped */
        if (!bit(m)) return from ^ (1u << x4_bits(m, 5));
        const uint32_t a = x4_read8(m), b = x4_read8(m);
        return a | b << 8 | x4_read8(m) << 16;
    }
    case -97:   /* a time, as an age or in full */
        if (bit(m)) return x4_read32(m);
        return (uint32_t)time - x4_bits(m, 8);
    case -96: {   /* ground entity */
        if (bit(m)) return 1022;
        if (bit(m)) return 0;
        const uint32_t low = x4_bits(m, 2);
        return low | x4_read8(m) << 2;
    }
    case -95:
        return 100u * x4_bits(m, 7);
    case -94:
    case -93:
        return x4_read8(m);
    case -92:
    case -91:
    case -90:   /* a coordinate */
        return x4_read32(m);
    case -85: {   /* a colour */
        if (bit(m)) return (from & 0x00ffffffu) | ((from >> 24) ? 0u : 0xff000000u);
        uint32_t v = from;
        if (!bit(m)) {
            const uint32_t r = x4_read8(m), g = x4_read8(m);
            v = r | g << 8 | x4_read8(m) << 16 | (from & 0xff000000u);
        }
        return (v & 0x00ffffffu) | (8u * x4_bits(m, 5)) << 24;
    }
    default: {
        if (!bit(m)) return 0;
        const int n = bits < 0 ? -bits : bits;
        if (n > 32) { m->bad = 1; return 0; }
        int have = n & 7;
        uint32_t v = x4_bits(m, have);
        for (; have < n; have += 8) v |= x4_read8(m) << have;
        const uint32_t mask = n >= 32 ? 0xffffffffu : (1u << n) - 1u;
        v ^= from & mask;
        if (bits < 0 && ((v >> (n - 1)) & 1u)) v |= ~mask;
        return v;
    }
    }
}

/* Reads field i of a table into to[]; from NULL means all zeroes. */
static void read_field(X4Msg *m, const X4Fields *f, int t, uint32_t i, int32_t time, const uint32_t *from, uint32_t *to)
{
    const uint8_t *e = f->table[t] + 4u * i;
    const uint32_t word = get16(e), old = from ? from[word] : 0u;
    if (e[3] != 2 && !bit(m)) { to[word] = old; return; }
    to[word] = read_value(m, time, (int8_t)e[2], old);
}

static int count_bits(uint32_t v)
{
    int n = 0;
    for (; v; v >>= 1) n++;
    return n;
}

/* Entity and client numbers are sent as steps from the one before. */
static uint32_t read_number(X4Msg *m, int bits)
{
    if (bit(m)) m->last_entity++;
    else if (bits != 10 || bit(m)) m->last_entity = (int32_t)x4_bits(m, bits);
    else m->last_entity += (int32_t)x4_bits(m, 4);
    return (uint32_t)m->last_entity;
}

/* ---- entities ---- */

static int entity_table(uint32_t etype)
{
    static const uint8_t T[18] = { 0, 1, 2, 3, 4, 0, 5, 6, 7, 8, 0, 0, 9, 10, 11, 0, 0, 12 };
    return T[etype < 17u ? etype : 17u];
}

/* The body of one entity, after its number: to[] starts as from. Returns 0 if it was removed. */
static int read_entity(X4Msg *m, const X4Fields *f, int32_t time, const uint32_t *from, uint32_t *to)
{
    if (from) memcpy(to, from, ENTITY_WORDS * 4u);
    else memset(to, 0, ENTITY_WORDS * 4u);
    if (bit(m)) return 0;
    if (!bit(m)) return 1;   /* as the baseline */
    const uint32_t lc = x4_bits(m, count_bits(f->count[0]));
    if (lc > ENTITY_WORDS) { m->bad = 1; return 1; }
    int t = 0;
    for (uint32_t i = 0; i < lc && !m->bad; i++) {
        if (i >= f->count[t]) { m->bad = 1; break; }
        read_field(m, f, t, i, time, from, to);
        if (i == 0) t = entity_table(to[f->at[X4F_E_TYPE]]);   /* the type, always first, picks the table of the rest */
    }
    return 1;
}

/* A baseline in g->base: [number][mask of the words that are not zero, two words][those words]. */
static void store_baseline(X4Game *g, uint32_t number, const uint32_t *w, int *full)
{
    uint32_t mask[2] = { 0, 0 }, n = 0;
    for (uint32_t i = 0; i < ENTITY_WORDS; i++)
        if (w[i]) { mask[i >> 5] |= 1u << (i & 31u); n++; }
    if (g->base_cap - g->base_len < 3u + n) { *full = 1; return; }
    uint32_t *out = g->base + g->base_len;
    *out++ = number;
    *out++ = mask[0];
    *out++ = mask[1];
    for (uint32_t i = 0; i < ENTITY_WORDS; i++)
        if (w[i]) *out++ = w[i];
    g->base_len += 3u + n;
    g->baselines++;
}

static uint32_t record_words(const uint32_t *r)
{
    uint32_t n = 3;
    for (int k = 1; k <= 2; k++)
        for (uint32_t v = r[k]; v; v &= v - 1u) n++;
    return n;
}

/* Fills w with the baseline of an entity. Numbers are asked for in rising order: *at carries the search on. */
static int load_baseline(const X4Game *g, uint32_t number, uint32_t *at, uint32_t *w)
{
    while (*at < g->base_len && g->base[*at] < number) *at += record_words(g->base + *at);
    if (*at >= g->base_len || g->base[*at] != number) return 0;
    const uint32_t *r = g->base + *at, *v = r + 3;
    for (uint32_t i = 0; i < ENTITY_WORDS; i++) w[i] = (r[1 + (i >> 5)] >> (i & 31u)) & 1u ? *v++ : 0u;
    return 1;
}

void x4_game_init(X4Game *g, const X4Fields *f, Session *s, uint32_t *base, uint32_t base_words)
{
    memset(g, 0, sizeof *g);
    g->fields = f;
    g->session = s;
    g->base = base;
    g->base_cap = base_words;
    for (int i = 0; i < 256; i++) g->to_local[i] = g->to_server[i] = g->clip_at[i] = g->ammo_at[i] = (uint8_t)i;
}

void x4_game_weapons(X4Game *g, const char *names, size_t len, const uint8_t *clip, const uint8_t *ammo)
{
    g->names = names;
    g->names_len = len;
    g->clip = clip;
    g->ammo = ammo;
}

/* Our number for a weapon name, or 0. */
static uint32_t local_weapon(const X4Game *g, const char *name, size_t len)
{
    uint32_t number = 1;
    for (size_t at = 0; at < g->names_len && number < 256u; number++) {
        size_t end = at;
        while (end < g->names_len && g->names[end] != '\n' && g->names[end] != '\r') end++;
        if (end - at == len && memcmp(g->names + at, name, len) == 0) return number;
        while (end < g->names_len && (g->names[end] == '\n' || g->names[end] == '\r')) end++;
        at = end;
    }
    return 0;
}

void x4_game_weapon_char(X4Game *g, uint8_t ch)
{
    if (!g->names) return;
    if (ch && ch != ' ') {
        if (g->word_len + 1u < sizeof g->word) g->word[g->word_len++] = (char)ch;
        return;
    }
    if (g->word_len) {   /* the server's weapons are numbered from 1 in list order, its types by first appearance */
        const uint32_t theirs = ++g->listed, ours = local_weapon(g, g->word, g->word_len);
        g->word_len = 0;
        if (theirs < 256u && ours) {
            g->to_local[theirs] = (uint8_t)ours;
            g->to_server[ours] = (uint8_t)theirs;
            if (g->clip && g->clip[ours] && !g->clip_at[g->clip[ours]]) g->clip_at[g->clip[ours]] = ++g->clips;
            if (g->ammo && g->ammo[ours] && !g->ammo_at[g->ammo[ours]]) g->ammo_at[g->ammo[ours]] = ++g->ammos;
        }
    }
}

/* A new level's weapon list is coming: forget the last one. */
static void weapons_reset(X4Game *g)
{
    if (!g->names) return;
    memset(g->to_local, 0, sizeof g->to_local);
    memset(g->to_server, 0, sizeof g->to_server);
    memset(g->clip_at, 0, sizeof g->clip_at);
    memset(g->ammo_at, 0, sizeof g->ammo_at);
    g->word_len = g->listed = 0;
    g->clips = g->ammos = 0;
}

/* The snapshot's weapon and type numbers, put into ours. */
static void localize_weapons(const X4Game *g)
{
    Session *s = g->session;
    if (!g->names) return;
    s->ps_weapon = g->to_local[s->ps_weapon & 255u];
    s->inv_selected = g->to_local[s->inv_selected & 255u];
    uint32_t owned[8];
    memset(owned, 0, sizeof owned);
    for (uint32_t w = 1; w < 128u; w++)
        if ((s->inv_owned[w >> 5] >> (w & 31u)) & 1u) {
            const uint32_t ours = g->to_local[w];
            if (ours) owned[ours >> 5] |= 1u << (ours & 31u);
        }
    memcpy(s->inv_owned, owned, sizeof owned);
    for (int k = 0; k < 4; k++)
        if (s->slot_type[k] == 1) s->slot_param[k] = g->to_local[s->slot_param[k] & 255u];
    for (uint32_t i = 0; i < s->n_blasts; i++) s->blasts[i].weapon = g->to_local[s->blasts[i].weapon & 255u];
    int32_t clip[128], ammo[128];
    memcpy(clip, s->inv_clip, sizeof clip);
    memcpy(ammo, s->inv_ammo, sizeof ammo);
    for (int t = 0; t < 128; t++) {
        s->inv_clip[t] = g->clip_at[t] && g->clip_at[t] < 128 ? clip[g->clip_at[t]] : 0;
        s->inv_ammo[t] = g->ammo_at[t] && g->ammo_at[t] < 128 ? ammo[g->ammo_at[t]] : 0;
    }
}

/* Reads a zero-ended string, keeping what fits. */
static void take_string(X4Msg *m, char *out, size_t cap)
{
    size_t n = 0;
    for (uint32_t c = x4_read8(m); c && !m->bad; c = x4_read8(m))
        if (n + 1u < cap) out[n++] = (char)c;
    if (cap) out[n] = 0;
}

void x4_game_name(X4Game *g, uint32_t client, const char *name)
{
    if (client >= SESSION_CLIENTS) return;
    char *out = g->session->names[client];
    size_t n = 0;
    for (; *name && n + 1u < sizeof g->session->names[0]; name++) {
        if (*name == '^' && name[1] >= '0' && name[1] <= '9') { name++; continue; }   /* a colour code */
        if (*name >= 32 && *name < 127) out[n++] = *name;
    }
    out[n] = 0;
}

int x4_game_baselines(X4Game *g, const uint8_t *data, uint32_t len)
{
    X4Msg m;
    x4_msg_init(&m, NULL, data, len);
    g->base_len = g->baselines = 0;
    int full = 0;
    for (;;) {
        const uint32_t op = x4_read8(&m);
        if (m.bad) return 0;
        if (op == OP_EOF) return !full;
        if (op == OP_BASELINE) {
            uint32_t w[ENTITY_WORDS];
            const uint32_t number = read_number(&m, 10);
            if (number >= END_ENTITY || !read_entity(&m, g->fields, 0, NULL, w) || m.bad) return 0;
            store_baseline(g, number, w, &full);
        } else if (op == OP_CONFIGCLIENT) {   /* slot, name, clan tag */
            const uint32_t client = x4_read8(&m);
            char name[32], clan[16];
            take_string(&m, name, sizeof name);
            take_string(&m, clan, sizeof clan);
            if (!m.bad) x4_game_name(g, client, name);
        } else return 0;
    }
}

/* An explosion is an event: on an entity that is only that event, on what a thrown grenade becomes when it goes off (a
 * plain entity), or on the missile itself, where a rocket or a launched grenade that hits something keeps it. */
#define ET_MISSILE 4u
#define ET_EVENTS 17u
#define EV_GRENADE_EXPLODE 45u        /* then rocket (two), flashbang and the weapon's own (two): smoke and stun */
#define EV_CUSTOM_EXPLODE_NOMARKS 50u
#define BOOM_NEW_MS 500               /* given to the session for this long, so a late frame still sees it */

/* Whether the entity's newest event is an explosion. */
static int exploded(const X4Fields *f, const uint32_t *w)
{
    const uint32_t type = w[f->at[X4F_E_TYPE]], seq = w[f->at[X4F_E_SEQUENCE]] & 255u;
    const uint32_t ev = type >= ET_EVENTS ? type - ET_EVENTS
                      : (type == 0u || type == ET_MISSILE) && seq ? w[f->at[X4F_E_EVENTS] + ((seq - 1u) & 3u)] & 255u : 0u;
    return ev >= EV_GRENADE_EXPLODE && ev <= EV_CUSTOM_EXPLODE_NOMARKS;
}

static void keep_entity(Session *s, const X4Fields *f, uint32_t number, const uint32_t *w)
{
    const uint32_t type = w[f->at[X4F_E_TYPE]];
    if ((type == 1 || type == 2 || type == 3 || type == 11) && s->n_ents < SESSION_ENTS) {
        struct SessEnt *e = &s->ents[s->n_ents++];
        memset(e, 0, sizeof *e);
        e->num = (uint16_t)number;
        e->etype = (uint8_t)type;
        e->model = (uint16_t)w[f->at[X4F_E_INDEX]];
        e->client = (uint16_t)w[f->at[X4F_E_CLIENT]];
        for (int k = 0; k < 3; k++) {
            e->origin[k] = as_float(w[f->at[X4F_E_ORIGIN] + k]);
            e->velocity[k] = as_float(w[f->at[X4F_E_VELOCITY] + k]);
        }
        e->yaw = as_float(w[f->at[X4F_E_YAW]]);
        e->eflags = w[f->at[X4F_E_FLAGS]];
    } else if (type == ET_MISSILE && !exploded(f, w) && s->n_blasts < SESSION_BLASTS) {   /* a grenade or rocket in flight */
        struct SessBlast *b = &s->blasts[s->n_blasts++];
        memset(b, 0, sizeof *b);
        b->num = (uint16_t)number;
        b->what = 1;
        b->weapon = (uint16_t)w[f->at[X4F_E_WEAPON]];
        b->client = (uint16_t)w[f->at[X4F_E_CLIENT]];
        for (int k = 0; k < 3; k++) {
            b->origin[k] = as_float(w[f->at[X4F_E_ORIGIN] + k]);
            b->velocity[k] = as_float(w[f->at[X4F_E_VELOCITY] + k]);
        }
    }
}

void x4_game_blasts_begin(X4Game *g)
{
    for (int i = 0; i < X4_BOOMS; i++) {
        if (!g->boom[i].seen) g->boom[i].used = 0;   /* gone from the last snapshot: its number may be used again */
        g->boom[i].seen = 0;
    }
}

void x4_game_blast(X4Game *g, uint32_t number, const uint32_t *w, int32_t time)
{
    const X4Fields *f = g->fields;
    Session *s = g->session;
    const uint32_t seq = w[f->at[X4F_E_SEQUENCE]] & 255u;
    if (!exploded(f, w)) return;
    const uint32_t key = number | seq << 10;
    int at = -1;
    for (int i = 0; i < X4_BOOMS; i++)
        if (g->boom[i].used && g->boom[i].key == key) { at = i; break; }
    if (at < 0) {
        for (int i = 0; i < X4_BOOMS && at < 0; i++)
            if (!g->boom[i].used) at = i;
        if (at < 0) return;
        g->boom[at].used = 1;
        g->boom[at].key = key;
        g->boom[at].since = time;
    }
    g->boom[at].seen = 1;
    if (time - g->boom[at].since >= BOOM_NEW_MS || s->n_blasts >= SESSION_BLASTS) return;
    struct SessBlast *b = &s->blasts[s->n_blasts++];
    memset(b, 0, sizeof *b);
    b->num = (uint16_t)number;
    b->what = 2;
    b->seq = (uint8_t)seq;
    b->weapon = (uint16_t)w[f->at[X4F_E_WEAPON]];
    b->client = (uint16_t)w[f->at[X4F_E_CLIENT]];
    for (int k = 0; k < 3; k++) b->origin[k] = as_float(w[f->at[X4F_E_ORIGIN] + k]);
}

/* Where the 1.7 player state keeps its shellshock (byte offsets 1580, 1584, 1588, in words); netfields.tbl does not
 * name them. */
#define PS_SHOCK_INDEX 395
#define PS_SHOCK_TIME 396
#define PS_SHOCK_DURATION 397
#define CS_SHELLSHOCKS 1954   /* configstring CS_SHELLSHOCKS + index names the shock */

void x4_game_shock(X4Game *g, const uint32_t *w)
{
    Session *s = g->session;
    const uint32_t index = w[PS_SHOCK_INDEX], at = w[PS_SHOCK_TIME], ms = w[PS_SHOCK_DURATION];
    if (index == g->shock_index && at == g->shock_time) return;
    g->shock_index = index;
    g->shock_time = at;
    if (!index || index >= X4_SHOCKS || !g->shock_of[index] || !ms || ms > 60000u) return;
    s->shock_kind = g->shock_of[index];
    s->shock_ms = (int)ms;
    s->shock_seq++;
}

/* A kill is an entity that is only an event: its type is 17 plus the event number. It names the victim and the attacker; the
 * parameter is the weapon, or with its top bit set the means of death. */
#define ET_OBITUARY (17u + 66u)
#define MOD_MELEE 7u
#define MOD_HEAD_SHOT 8u

static void note_kill(X4Game *g, uint32_t number, const uint32_t *w)
{
    const X4Fields *f = g->fields;
    Session *s = g->session;
    if (w[f->at[X4F_E_TYPE]] != ET_OBITUARY) return;
    if (g->n_obit < X4_OBITS) g->obit[g->n_obit++] = (uint16_t)number;
    for (uint32_t i = 0; i < g->n_obit_before; i++)
        if (g->obit_before[i] == number) return;   /* counted already */
    const uint32_t parm = w[f->at[X4F_E_PARM]];
    const uint32_t how = parm & 0x80u ? parm & 0x7fu : 0u;
    const uint32_t k = s->kill_seq % SESSION_KILLS;
    s->kills[k].victim = (uint16_t)w[f->at[X4F_E_OTHER]];
    s->kills[k].killer = (uint16_t)w[f->at[X4F_E_ATTACKER]];
    s->kills[k].headshot = (uint8_t)(how == MOD_HEAD_SHOT);
    s->kills[k].melee = (uint8_t)(how == MOD_MELEE);
    s->kills[k].weapon = parm & 0x80u ? 0u : g->to_local[parm & 255u];
    s->kill_seq++;
}

/* A player entity carries its last four events in a ring and counts them; firing is one of two events. */
#define EV_FIRE_WEAPON 26u
#define EV_FIRE_WEAPON_LASTSHOT 27u

void x4_game_shots(X4Game *g, uint32_t number, const uint32_t *w)
{
    const X4Fields *f = g->fields;
    Session *s = g->session;
    if (number >= SESSION_CLIENTS || w[f->at[X4F_E_TYPE]] != 1u) return;
    const uint32_t seq = w[f->at[X4F_E_SEQUENCE]] & 255u, bit = 1u << (number & 31u), half = number >> 5;
    uint32_t fresh = g->heard_before[half] & bit ? (seq - g->event_at[number]) & 255u : 0u;   /* just come into view: nothing is new */
    g->event_at[number] = (uint8_t)seq;
    g->heard[half] |= bit;
    if (!fresh || fresh > 127u || number == s->client_num) return;
    if (fresh > 4u) fresh = 4u;
    for (uint32_t i = seq - fresh; i != seq; i++) {
        const uint32_t ev = w[f->at[X4F_E_EVENTS] + (i & 3u)] & 255u;
        if (ev != EV_FIRE_WEAPON && ev != EV_FIRE_WEAPON_LASTSHOT) continue;
        const uint32_t k = s->shot_seq % SESSION_SHOTS;
        const uint32_t held = w[f->at[X4F_E_WEAPON]] & 255u;
        s->shots[k].weapon = (uint16_t)(g->names ? g->to_local[held] : held);
        s->shots[k].client = (uint16_t)number;
        for (int a = 0; a < 3; a++) s->shots[k].origin[a] = as_float(w[f->at[X4F_E_ORIGIN] + a]);
        s->shot_seq++;
        break;   /* once a snapshot is enough to hear */
    }
}

/* ---- the earlier snapshots a delta is made against ---- */

/* A snapshot is kept as the server numbers things, with zero words left out: [player state][health, active
 * objectives, hud counts][ammo][clips][hud elements][weapon models][entity count][number, entity]...[client count][number, client]... */

/* Where a record is being written. full: it did not fit, and will not be kept. */
typedef struct { uint32_t *at, *end; int full; } Keep;

static void keep_word(Keep *k, uint32_t v)
{
    if (k->full || k->at >= k->end) { k->full = 1; return; }
    *k->at++ = v;
}

/* n words as a mask of those that are not zero, then those. */
static void keep_words(Keep *k, const uint32_t *w, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 32u) {
        uint32_t mask = 0;
        for (uint32_t j = i; j < n && j < i + 32u; j++)
            if (w[j]) mask |= 1u << (j - i);
        keep_word(k, mask);
    }
    for (uint32_t i = 0; i < n; i++)
        if (w[i]) keep_word(k, w[i]);
}

/* The next n words of a record (all zeroes when there is none). Returns where the record goes on. */
static const uint32_t *take_words(const uint32_t *r, uint32_t *w, uint32_t n)
{
    if (!r) { memset(w, 0, 4u * n); return NULL; }
    const uint32_t *v = r + (n + 31u) / 32u;
    for (uint32_t i = 0; i < n; i++) w[i] = (r[i >> 5] >> (i & 31u)) & 1u ? *v++ : 0u;
    return v;
}

/* The entities or clients of the record a delta is made against, taken in their rising order. */
typedef struct { const uint32_t *at; uint32_t left, words; } Old;

static void old_open(Old *o, const uint32_t *r, uint32_t words)
{
    o->left = r ? *r : 0u;
    o->at = r ? r + 1 : NULL;
    o->words = words;
}

static uint32_t old_number(const Old *o) { return o->left ? o->at[0] : 0xffffffffu; }

static void old_take(Old *o, uint32_t *w)
{
    o->at = take_words(o->at + 1, w, o->words);
    o->left--;
}

static const X4Frame *kept(const X4Game *g, uint32_t number)
{
    const X4Frame *fr = &g->frames[number % X4_FRAMES];
    return fr->len && fr->number == number ? fr : NULL;
}

int x4_game_has(const X4Game *g, uint32_t number) { return kept(g, number) != NULL; }

void x4_game_history(X4Game *g, uint32_t *words, uint32_t n)
{
    g->hist = words;
    g->hist_cap = words ? n : 0u;
    g->hist_head = 0;
    memset(g->frames, 0, sizeof g->frames);
}

/* Room for a record: after the last one, or from the start again, and never over the record being read. */
static void keep_begin(const X4Game *g, const X4Frame *base, Keep *k, uint32_t *start)
{
    uint32_t at = g->hist_head, end = g->hist_cap;
    const uint32_t want = (base ? base->len : g->hist_cap / 3u) + g->hist_cap / 16u;
    if (g->hist_cap - at < want) at = 0;
    if (base) {
        if (at < base->at + base->len && base->at < at + want) {   /* it would run into the base: past it, or the start */
            at = base->at + base->len;
            if (g->hist_cap - at < want) at = 0;
        }
        if (base->at >= at) end = base->at;
    }
    *start = at;
    k->full = !g->hist;
    k->at = g->hist ? g->hist + at : NULL;
    k->end = g->hist ? g->hist + end : NULL;
}

/* The record is complete: forget those it was written over, and note it. */
static void keep_end(X4Game *g, const Keep *k, uint32_t start, uint32_t number)
{
    if (!g->hist) return;
    const uint32_t used = (uint32_t)(k->at - (g->hist + start));
    for (int i = 0; i < X4_FRAMES; i++) {
        X4Frame *fr = &g->frames[i];
        if (fr->len && fr->at < start + used && start < fr->at + fr->len) fr->len = 0;
    }
    X4Frame *fr = &g->frames[number % X4_FRAMES];
    fr->len = 0;
    if (k->full) return;
    fr->number = number;
    fr->at = start;
    fr->len = used;
    g->hist_head = start + used;
    g->frame_words = used;
}

/* ---- the player state ---- */

/* One hud element as it is shown. */
static void show_hud(const X4Fields *f, Session *s, const uint32_t *w, uint32_t *total)
{
    if (!w[f->at[X4F_H_TYPE]]) return;
    (*total)++;
    if (w[f->at[X4F_H_TYPE]] == 6u && s->hit_mat && w[f->at[X4F_H_MATERIAL]] == s->hit_mat && w[f->at[X4F_H_FADE_TIME]]
        && (int32_t)w[f->at[X4F_H_FADE_START]] != s->hit_start) {   /* a new fade of the hitmarker: we hit someone */
        s->hit_start = (int32_t)w[f->at[X4F_H_FADE_START]];
        s->hit_ms = (int32_t)w[f->at[X4F_H_FADE_TIME]];
        s->hit_seq++;
    }
    if (s->n_hud >= SESSION_HUD) return;
    struct SessHud *e = &s->hud[s->n_hud++];
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)w[f->at[X4F_H_TYPE]];
    e->x = as_float(w[f->at[X4F_H_X]]);
    e->y = as_float(w[f->at[X4F_H_Y]]);
    e->z = as_float(w[f->at[X4F_H_Z]]);
    e->font_scale = as_float(w[f->at[X4F_H_SCALE]]);
    e->align_org = (uint8_t)w[f->at[X4F_H_ALIGN_ORG]];
    e->align_screen = (uint8_t)w[f->at[X4F_H_ALIGN_SCREEN]];
    for (int k = 0; k < 4; k++) e->color[k] = (uint8_t)(w[f->at[X4F_H_COLOR]] >> (8 * k));
    e->label = (uint16_t)w[f->at[X4F_H_LABEL]];
    e->text = (uint16_t)w[f->at[X4F_H_TEXT]];
    e->value = as_float(w[f->at[X4F_H_VALUE]]);
    e->time = (int32_t)w[f->at[X4F_H_TIME]];
    e->fx_birth = (int32_t)w[HUD_FX_BIRTH];
    e->fx_decay_at = (uint16_t)w[HUD_FX_DECAY_AT];
    e->fx_decay_ms = (uint16_t)w[HUD_FX_DECAY_MS];
}

/* One of the two hud lists. *old walks the old_n elements it had before. Returns how many it has now. */
static uint32_t read_hud_list(X4Msg *m, const X4Fields *f, int32_t time, Session *s, const uint32_t **old, uint32_t old_n,
                              Keep *k, uint32_t *total)
{
    const uint32_t used = x4_bits(m, 5);
    if (used > HUD_LIST) { m->bad = 1; return 0; }
    uint32_t w[HUD_WORDS];
    for (uint32_t i = 0; i < used && !m->bad; i++) {
        if (i < old_n) *old = take_words(*old, w, HUD_WORDS);
        else memset(w, 0, sizeof w);
        const uint32_t last = x4_bits(m, 6);
        if (last >= f->count[X4T_HUD]) { m->bad = 1; return 0; }
        for (uint32_t j = 0; j <= last; j++) read_field(m, f, X4T_HUD, j, time, w, w);
        keep_words(k, w, HUD_WORDS);
        show_hud(f, s, w, total);
    }
    for (uint32_t i = used; i < old_n; i++) *old = take_words(*old, w, HUD_WORDS);
    return used;
}

/* The playerstate, against the one of the record base (against an empty one without it). Returns where the base
 * record goes on (its entities). */
static const uint32_t *read_player(X4Msg *m, X4Game *g, int32_t time, const uint32_t *base, Keep *k)
{
    const X4Fields *f = g->fields;
    Session *s = g->session;
    uint32_t w[PLAYER_WORDS], head[4] = { 0, 0, 0, 0 }, ammo[64], clip[128], models[32];
    base = take_words(base, w, PLAYER_WORDS);
    if (base) { memcpy(head, base, sizeof head); base += 4; }
    base = take_words(base, ammo, 64);
    base = take_words(base, clip, 128);

    const uint32_t whole = bit(m);   /* origin and velocity follow, in full (they are left out when ours matched) */
    const uint32_t lc = x4_bits(m, count_bits(f->count[X4T_PLAYER]));
    if (lc > f->count[X4T_PLAYER]) { m->bad = 1; return NULL; }
    for (uint32_t i = 0; i < lc && !m->bad; i++) {
        const uint8_t *e = f->table[X4T_PLAYER] + 4u * i;
        if (whole && e[3] == 3) {   /* sent whatever the old value, and coded against nothing */
            const uint32_t word = get16(e);
            if (bit(m)) w[word] = read_value(m, time, (int8_t)e[2], 0u);
        } else read_field(m, f, X4T_PLAYER, i, time, w, w);
    }

    if (bit(m)) {   /* stats: health first */
        const uint32_t which = x4_bits(m, 5);
        for (int i = 0; i < 3; i++)
            if (which & (1u << i)) { const int32_t v = (int16_t)read16(m); if (i == 0) head[0] = (uint32_t)v; }
        if (which & 8u) (void)x4_bits(m, 6);
        if (which & 16u) (void)x4_read8(m);
    }
    if (bit(m))
        for (int j = 0; j < 4; j++)
            if (bit(m)) {
                const uint32_t mask = read16(m);
                for (int i = 0; i < 16; i++)
                    if (mask & (1u << i)) ammo[16 * j + i] = (uint32_t)(int32_t)(int16_t)read16(m);
            }
    for (int j = 0; j < 8; j++)
        if (bit(m)) {
            const uint32_t mask = read16(m);
            for (int i = 0; i < 16; i++)
                if (mask & (1u << i)) clip[16 * j + i] = (uint32_t)(int32_t)(int16_t)read16(m);
        }
    if (bit(m)) {
        head[1] = 0;
        for (int o = 0; o < 16 && !m->bad; o++) {
            const uint32_t state = x4_bits(m, 3);
            uint32_t ow[OBJ_WORDS];
            memset(ow, 0, sizeof ow);
            if (bit(m))
                for (uint32_t i = 0; i < f->count[X4T_OBJECTIVE]; i++) read_field(m, f, X4T_OBJECTIVE, i, time, ow, ow);
            if (state) head[1]++;
        }
    }

    s->n_hud = 0;
    uint32_t huds = 0;
    const uint32_t old_n[2] = { head[2], head[3] };
    keep_words(k, w, PLAYER_WORDS);
    uint32_t *kept_head = k->at;
    for (int i = 0; i < 4; i++) keep_word(k, head[i]);
    keep_words(k, ammo, 64);
    keep_words(k, clip, 128);
    if (bit(m)) {
        for (int list = 0; list < 2 && !m->bad; list++)
            head[2 + list] = read_hud_list(m, f, time, s, &base, old_n[list], k, &huds);
    } else {
        uint32_t hw[HUD_WORDS];
        for (uint32_t i = 0; i < old_n[0] + old_n[1]; i++) {
            base = take_words(base, hw, HUD_WORDS);
            keep_words(k, hw, HUD_WORDS);
            show_hud(f, s, hw, &huds);
        }
    }
    if (!k->full && kept_head) memcpy(kept_head, head, sizeof head);
    s->hud_count = huds;
    s->obj_active = head[1];
    base = take_words(base, models, 32);   /* weapon models: a byte for each of the server's weapons */
    if (bit(m))
        for (int i = 0; i < 128; i++) {
            const uint32_t shift = 8u * (uint32_t)(i & 3);
            models[i >> 2] = (models[i >> 2] & ~(255u << shift)) | x4_read8(m) << shift;
        }
    keep_words(k, models, 32);
    if (m->bad) return NULL;

    for (int i = 0; i < 128; i++) {
        s->inv_ammo[i] = i < 64 ? (int32_t)ammo[i] : 0;
        s->inv_clip[i] = (int32_t)clip[i];
    }
    for (int a = 0; a < 3; a++) {
        s->origin[a] = as_float(w[f->at[X4F_ORIGIN] + a]);
        s->velocity[a] = as_float(w[f->at[X4F_VELOCITY] + a]);
        s->viewangles[a] = as_float(w[f->at[X4F_VIEWANGLES] + a]);
        s->delta_angles[a] = as_float(w[f->at[X4F_DELTA_ANGLES] + a]);
    }
    s->health = (int32_t)head[0];
    s->command_time = (int32_t)w[f->at[X4F_COMMAND_TIME]];
    s->pm_type = w[f->at[X4F_PM_TYPE]];
    s->pm_flags = w[f->at[X4F_PM_FLAGS]];
    s->weap_flags = w[f->at[X4F_WEAP_FLAGS]];
    s->speed = (int32_t)w[f->at[X4F_SPEED]];
    s->ground_entity = w[f->at[X4F_GROUND_ENTITY]];
    s->jump_time = (int32_t)w[f->at[X4F_JUMP_TIME]];
    s->client_num = w[f->at[X4F_CLIENT_NUM]];
    s->ps_weapon = w[f->at[X4F_WEAPON]];
    s->ps_camo = (uint8_t)(models[(s->ps_weapon & 127u) >> 2] >> (8u * (s->ps_weapon & 3u)));
    s->inv_selected = w[f->at[X4F_WEAPON]];
    s->weapon_state = w[f->at[X4F_WEAPON_STATE]];
    s->ads_frac = as_float(w[f->at[X4F_ADS_FRAC]]);
    s->view_height = as_float(w[f->at[X4F_VIEW_HEIGHT]]);
    s->damage_event = w[f->at[X4F_DAMAGE_EVENT]];
    s->damage_yaw = w[f->at[X4F_DAMAGE_YAW]];
    s->damage_pitch = w[f->at[X4F_DAMAGE_PITCH]];
    s->damage_count = w[f->at[X4F_DAMAGE_COUNT]];
    memset(s->inv_owned, 0, sizeof s->inv_owned);
    for (int a = 0; a < 4; a++) {
        s->inv_owned[a] = w[f->at[X4F_WEAPONS] + a];
        s->slot_type[a] = (uint8_t)w[f->at[X4F_SLOT_TYPE] + a];
        s->slot_param[a] = (uint16_t)w[f->at[X4F_SLOT_PARAM] + a];
    }
    s->sprint_up_required = (int32_t)w[f->at[X4F_SPRINT_UP]];
    s->sprint_delay = (int32_t)w[f->at[X4F_SPRINT_DELAY]];
    s->sprint_start = (int32_t)w[f->at[X4F_SPRINT_START]];
    s->sprint_end = (int32_t)w[f->at[X4F_SPRINT_END]];
    s->sprint_start_max = (int32_t)w[f->at[X4F_SPRINT_MAX]];
    s->move_speed_scale = as_float(w[f->at[X4F_SPEED_SCALE]]);
    s->perks = w[f->at[X4F_PERKS]];
    if (f->at[X4F_BOB_CYCLE] != X4_NO_FIELD && f->at[X4F_HOLD_BREATH] != X4_NO_FIELD) {
        s->bob_cycle = (uint8_t)w[f->at[X4F_BOB_CYCLE]];
        s->hold_breath = as_float(w[f->at[X4F_HOLD_BREATH]]);
        s->feel_ok = 1;
    }
    x4_game_shock(g, w);
    return base;
}

/* ---- the snapshot ---- */

/* One entity of the snapshot: into the session and into its record. */
static void take_entity(X4Game *g, Keep *k, uint32_t number, const uint32_t *w, uint32_t *total, int32_t time)
{
    (*total)++;
    keep_word(k, number);
    keep_words(k, w, ENTITY_WORDS);
    keep_entity(g->session, g->fields, number, w);
    note_kill(g, number, w);
    x4_game_shots(g, number, w);
    x4_game_blast(g, number, w, time);
}

static void take_client(X4Game *g, Keep *k, uint32_t n, const uint32_t *w, uint32_t *total)
{
    const X4Fields *f = g->fields;
    Session *s = g->session;
    (*total)++;
    keep_word(k, n);
    keep_words(k, w, CLIENT_WORDS);
    if (n >= SESSION_CLIENTS) return;
    s->team[n] = (uint8_t)w[f->at[X4F_C_TEAM]];
    if (!(w[f->at[X4F_C_NAME]] & 0xffu)) return;
    size_t c = 0;
    for (; c + 1 < sizeof s->names[0] && c < 16u; c++) {
        const char ch = (char)(w[f->at[X4F_C_NAME] + c / 4u] >> (8u * (c % 4u)));
        if (!ch) break;
        s->names[n][c] = ch >= 32 && ch < 127 ? ch : '?';
    }
    s->names[n][c] = 0;
}

int x4_game_snapshot(X4Game *g, X4Msg *m, uint32_t number)
{
    const X4Fields *f = g->fields;
    Session *s = g->session;
    const int32_t time = (int32_t)x4_read32(m);
    const uint32_t delta = x4_read8(m);
    (void)x4_read8(m);   /* flags */
    if (m->bad) { s->snaps_bad++; return 0; }
    const X4Frame *from = NULL;
    if (delta) {
        from = kept(g, number - delta);
        if (!from) { g->delta_missed++; return 0; }   /* not kept: the next movement asks for a whole one */
    }
    Keep k;
    uint32_t start;
    keep_begin(g, from, &k, &start);
    const uint32_t *base = read_player(m, g, time, from ? g->hist + from->at : NULL, &k);
    if (m->bad) { k.full = 1; keep_end(g, &k, start, number); s->snaps_bad++; return 0; }

    memcpy(s->prev_ents, s->ents, sizeof s->ents);
    s->n_prev = s->n_ents;
    s->n_ents = s->n_blasts = 0;
    memcpy(g->obit_before, g->obit, sizeof g->obit);
    g->n_obit_before = g->n_obit;
    g->n_obit = 0;
    memcpy(g->heard_before, g->heard, sizeof g->heard);
    memset(g->heard, 0, sizeof g->heard);
    x4_game_blasts_begin(g);
    uint32_t total = 0, at = 0, w[ENTITY_WORDS], old[ENTITY_WORDS];
    uint32_t *count = k.at;
    keep_word(&k, 0);
    Old o;
    old_open(&o, base, ENTITY_WORDS);
    m->last_entity = -1;
    while (!m->bad) {
        const uint32_t n = read_number(m, 10);
        if (n > END_ENTITY) m->bad = 1;
        if (m->bad) break;
        while (old_number(&o) < n) {   /* not mentioned: as it was */
            const uint32_t same = old_number(&o);
            old_take(&o, w);
            take_entity(g, &k, same, w, &total, time);
        }
        if (n == END_ENTITY) break;
        const uint32_t *prior = NULL;
        if (old_number(&o) == n) { old_take(&o, old); prior = old; }
        else if (load_baseline(g, n, &at, old)) prior = old;
        if (!read_entity(m, f, time, prior, w)) continue;
        take_entity(g, &k, n, w, &total, time);
    }
    s->ents_total = total;
    if (!k.full && count) *count = total;

    /* the clients: team and name */
    uint32_t cw[CLIENT_WORDS], clients = 0;
    while (o.left) old_take(&o, w);   /* nothing is left unless the message was bad */
    Old oc;
    old_open(&oc, o.at, CLIENT_WORDS);
    memset(s->team, 0, sizeof s->team);
    count = k.at;
    keep_word(&k, 0);
    m->last_entity = -1;
    while (!m->bad && bit(m)) {
        const uint32_t n = read_number(m, 6);
        while (old_number(&oc) < n) {
            const uint32_t same = old_number(&oc);
            old_take(&oc, cw);
            take_client(g, &k, same, cw, &clients);
        }
        if (old_number(&oc) == n) old_take(&oc, cw);
        else memset(cw, 0, sizeof cw);
        if (bit(m)) continue;     /* removed */
        if (bit(m)) {
            const uint32_t lc = x4_bits(m, count_bits(f->count[X4T_CLIENT]));
            if (lc > f->count[X4T_CLIENT]) { m->bad = 1; break; }
            for (uint32_t i = 0; i < lc; i++) read_field(m, f, X4T_CLIENT, i, time, cw, cw);
        }
        if (!m->bad) take_client(g, &k, n, cw, &clients);
    }
    while (!m->bad && oc.left) {
        const uint32_t same = old_number(&oc);
        old_take(&oc, cw);
        take_client(g, &k, same, cw, &clients);
    }
    if (!k.full && count) *count = clients;
    if (m->bad) k.full = 1;
    keep_end(g, &k, start, number);   /* what it was written over is gone either way */
    if (m->bad) { s->snaps_bad++; s->ents_bad++; return 0; }
    if (delta) g->deltas++;
    /* what the drawing code expects of a player entity: stance in pm_flags, weapon state 5 while firing, the team flag */
    for (uint32_t i = 0; i < s->n_ents; i++) {
        struct SessEnt *e = &s->ents[i];
        const uint32_t flags = e->eflags;
        e->pm_flags = flags & 8u ? 1u : flags & 4u ? 2u : 0u;
        e->weapon_state = flags & 0x40u ? 5u : 0u;
        e->eflags = e->client < SESSION_CLIENTS && s->team[e->client] == 2u ? 2u : 0u;
    }
    localize_weapons(g);
    s->snap_num = number;
    s->prev_snap_time = s->snap_time;
    s->snap_time = time;
    s->snapshot_seen = 1;
    s->snaps_ok++;
    s->ents_ok++;
    s->ui_ok++;
    return 1;
}

/* ---- strings and commands ---- */

void x4_game_level(X4Game *g)
{
    Session *s = g->session;
    s->snaps_ok = s->n_ents = s->n_prev = s->n_hud = s->n_blasts = s->n_cmds = 0;
    s->snapshot_seen = 0;
    s->have_server_id = 0;
    s->open_menu[0] = 0;
    memset(g->menu, 0, sizeof g->menu);
    x4_game_history(g, NULL, 0);
    g->n_obit = g->n_obit_before = 0;
    memset(g->heard, 0, sizeof g->heard);
    memset(g->boom, 0, sizeof g->boom);
    memset(g->shock_of, 0, sizeof g->shock_of);
    g->shock_index = g->shock_time = 0;
    weapons_reset(g);
}

void x4_game_string(X4Game *g, int index, const char *value)
{
    if (index >= CS_MENUS && index < CS_MENUS + MENUS) snprintf(g->menu[index - CS_MENUS], sizeof g->menu[0], "%.23s", value);
    if (index >= CS_SHELLSHOCKS && index < CS_SHELLSHOCKS + X4_SHOCKS)
        g->shock_of[index - CS_SHELLSHOCKS] = !*value ? 0 : strstr(value, "flash") ? 1 : strstr(value, "concussion") ? 2 : 3;
    session_configstring(g->session, index, value);
}

static int leading_number(const char **p)
{
    int v = 0, any = 0;
    for (; **p >= '0' && **p <= '9' && v < 100000; (*p)++, any = 1) v = v * 10 + (**p - '0');
    return any ? v : -1;
}

/* The next number of a list, with its sign. 0 at the end. */
static int next_number(const char **p, int32_t *out)
{
    const char *q = *p;
    while (*q == ' ') q++;
    const int negative = *q == '-';
    if (negative) q++;
    if (*q < '0' || *q > '9') return 0;
    int32_t v = 0;
    for (; *q >= '0' && *q <= '9'; q++)
        if (v < 100000000) v = v * 10 + (*q - '0');
    *out = negative ? -v : v;
    *p = q;
    return 1;
}

/* b <rows> <axis> <allies> <limit> and per row: client score ping deaths icon kills assists, best first. */
static void read_scores(Session *s, const char *p)
{
    int32_t rows, axis, allies, limit, v[7];
    if (!next_number(&p, &rows) || !next_number(&p, &axis) || !next_number(&p, &allies) || !next_number(&p, &limit)) return;
    s->score_axis = axis;
    s->score_allies = allies;
    s->n_scores = 0;
    while (rows-- > 0 && s->n_scores < SESSION_SCORES) {
        for (int i = 0; i < 7; i++)
            if (!next_number(&p, &v[i])) return;
        if (v[0] < 0 || v[0] >= SESSION_CLIENTS) continue;
        const uint32_t r = s->n_scores++;
        s->scores[r].client = (uint16_t)v[0];
        s->scores[r].score = v[1];
        s->scores[r].ping = v[2] < 0 ? 0 : v[2];   /* -1: still connecting */
        s->scores[r].deaths = v[3];
        s->scores[r].kills = v[5];
        s->scores[r].assists = v[6];
        s->scores[r].team = s->team[v[0]];
    }
}

void x4_game_command(X4Game *g, const char *text)
{
    Session *s = g->session;
    s->cmds_taken++;
    snprintf(s->last_cmd, sizeof s->last_cmd, "%.*s", (int)sizeof s->last_cmd - 1, text);
    if (!text[0] || text[1] != ' ') return;
    const char *p = text + 2;
    if (text[0] == 'b') { read_scores(s, p); return; }   /* the scoreboard, asked for with "score" */
    const int n = leading_number(&p);
    if (n < 0) return;
    if (text[0] == 'a') {   /* a <weapon>: the server wants this one in hand */
        s->weapon_asked = n < 256 ? (g->names ? g->to_local[n] : (uint32_t)n) : 0u;
        s->weapon_ask_seq++;
    } else if (text[0] == 'd') {   /* d <index> <value>: a configstring changed */
        if (*p == ' ') p++;
        x4_game_string(g, n, p);
    } else if (text[0] == 't' && n < MENUS && g->menu[n][0]) {   /* t <menu>: open it */
        snprintf(s->open_menu, sizeof s->open_menu, "%s", g->menu[n]);
        s->menu_seq++;
    }
}

uint32_t x4_weapon_fallback(const Session *s, uint32_t last, const uint8_t primary[256])
{
    if (last && last < 256u && ((s->inv_owned[last >> 5] >> (last & 31u)) & 1u)) return last;
    for (uint32_t w = 1; w < 256u; w++)
        if (primary[w] && ((s->inv_owned[w >> 5] >> (w & 31u)) & 1u)) return w;
    return 0;
}

void x4_game_outgoing(const X4Game *g, const char *text, char *out)
{
    snprintf(out, SESSION_CMD_MAX, "%.*s", SESSION_CMD_MAX - 1, text);
    if (strncmp(text, "mr ", 3) != 0) return;
    const char *name = strchr(text + 3, ' ');   /* mr <server id> <menu> <response> */
    const char *response = name ? strchr(name + 1, ' ') : NULL;
    if (!response) return;
    const size_t len = (size_t)(response - name - 1);
    for (int i = 0; i < MENUS; i++)
        if (strlen(g->menu[i]) == len && memcmp(g->menu[i], name + 1, len) == 0) {
            snprintf(out, SESSION_CMD_MAX, "%.*s %d%.60s", (int)(name - text), text, i, response);
            return;
        }
}

/* ---- user commands ---- */

uint32_t x4_command_hash(const char *s)
{
    uint32_t h = 0;
    for (uint32_t i = 0; i < 32u && s[i]; i++) h += (uint32_t)(int32_t)(signed char)s[i] * (119u + i);
    return h ^ (uint32_t)((int32_t)h >> 10) ^ (uint32_t)((int32_t)h >> 20);
}

/* Each value is sent flagged as changed, so that nothing depends on what the server takes as the command before. */
static void put_keyed_bits(X4Out *o, uint32_t key, uint32_t v, int n) { x4_put_bits(o, (v ^ key) & ((1u << n) - 1u), n); }

static void put_short(X4Out *o, uint32_t key, uint32_t v)
{
    x4_put_bits(o, 1, 1);
    x4_put8(o, v ^ key);
    x4_put8(o, (v ^ key) >> 8);
}

static void put_changed(X4Out *o, uint32_t key, uint32_t v, int n)
{
    x4_put_bits(o, 1, 1);
    put_keyed_bits(o, key, v, n);
}

void x4_game_move(X4Out *o, const X4Game *g, uint32_t key, uint32_t ack, const UserCmd *c)
{
    const uint32_t buttons = (uint32_t)c->buttons & 0x1fffffu;
    const uint32_t move = (c->forwardmove > 10 ? 1u : c->forwardmove < -10 ? 2u : 0u)
                        | (c->rightmove > 10 ? 4u : c->rightmove < -10 ? 8u : 0u);
    x4_put_bits(o, x4_game_has(g, ack) ? 0 : 1, 3);   /* movement: the next snapshot as a delta on ack, or whole */
    x4_put8(o, 1);          /* one command */
    x4_put_bits(o, 0, 1);   /* its time in full */
    x4_put32(o, (uint32_t)c->server_time);
    put_keyed_bits(o, key, 1, 1);   /* the command follows */
    put_keyed_bits(o, key, 1, 1);   /* in the long form */
    put_keyed_bits(o, key, buttons & 1u, 1);
    put_short(o, key, (uint32_t)c->angles[0]);
    put_short(o, key, (uint32_t)c->angles[1]);
    put_changed(o, key, move, 4);
    key ^= (uint32_t)c->server_time;
    put_short(o, key, (uint32_t)c->angles[2]);
    put_changed(o, key, buttons >> 1, 20);
    put_changed(o, key, g->to_server[c->weapon] & 127u, 7);
    put_changed(o, key, g->to_server[c->offhand_index] & 127u, 7);
    if (buttons & 0x10000u)
        for (int i = 0; i < 2; i++) { x4_put_bits(o, 1, 1); x4_put8(o, (uint32_t)c->selected_location[i] ^ key); }
    if (buttons & 4u) {   /* a melee charge */
        put_short(o, key, (uint32_t)(int32_t)(c->melee_charge_yaw * (65536.0f / 360.0f)));
        put_changed(o, key, c->melee_charge_dist, 8);
    }
    for (int i = 0; i < 4; i++) x4_put32(o, 0);   /* no predicted position or time of ours */
}
