/* See session.h. SPDX-License-Identifier: GPL-3.0-only */
#include "network/session.h"

#include <math.h>
#include <string.h>
#include <stdio.h>

#include "network/ps_fields.h"

/* ---- bit writer / reader: least significant bit first, like net::bits ---- */
typedef struct { uint8_t *p; uint32_t cap, bytes; uint8_t used; int overflow; } BW;
typedef struct { const uint8_t *p; uint32_t n_bits, pos; int err; } BR;

static void bw_bits(BW *w, uint32_t v, uint32_t n)
{
    uint64_t x = n >= 32 ? v : (v & ((1u << n) - 1u));
    while (n > 0) {
        if (w->used == 0) {
            if (w->bytes >= w->cap) { w->overflow = 1; return; }
            w->p[w->bytes++] = 0;
        }
        uint32_t room = 8u - w->used, take = room < n ? room : n;
        w->p[w->bytes - 1] |= (uint8_t)((x & ((1u << take) - 1u)) << w->used);
        w->used = (uint8_t)((w->used + take) % 8u);
        x >>= take;
        n -= take;
    }
}
static void bw_u32(BW *w, uint32_t v) { bw_bits(w, v, 32); }
static void bw_u16(BW *w, uint32_t v) { bw_bits(w, v, 16); }
static void bw_uvar(BW *w, uint32_t v)
{
    for (;;) {
        bw_bits(w, v & 15u, 4);
        v >>= 4;
        bw_bits(w, v != 0, 1);
        if (!v) break;
    }
}

static void bw_ivar(BW *w, int32_t v) { bw_uvar(w, (uint32_t)((v << 1) ^ (v >> 31))); }
static void bw_string(BW *w, const char *t)
{
    uint32_t n = (uint32_t)strlen(t);
    bw_uvar(w, n);
    w->used = 0;   /* strings start on a byte boundary */
    if (w->bytes + n > w->cap) { w->overflow = 1; return; }
    memcpy(w->p + w->bytes, t, n);
    w->bytes += n;
}

static uint32_t br_bits(BR *r, uint32_t n)
{
    if (r->err || r->n_bits - r->pos < n) { r->err = 1; return 0; }
    uint64_t v = 0;
    uint32_t got = 0;
    while (got < n) {
        uint32_t off = r->pos % 8u, take = 8u - off;
        if (take > n - got) take = n - got;
        v |= (uint64_t)((r->p[r->pos / 8u] >> off) & ((1u << take) - 1u)) << got;
        got += take;
        r->pos += take;
    }
    return (uint32_t)v;
}
static uint32_t br_uvar(BR *r)
{
    uint32_t v = 0, shift = 0;
    for (;;) {
        if (shift >= 32) { r->err = 1; return 0; }
        v |= br_bits(r, 4) << shift;
        shift += 4;
        if (r->err) return 0;
        if (!br_bits(r, 1)) return v;
    }
}
/* Aligns to a byte and returns a pointer to n bytes, or NULL. */
static const uint8_t *br_bytes(BR *r, uint32_t n)
{
    uint32_t start = (r->pos + 7u) / 8u;
    if (r->err || n > r->n_bits / 8u || start > r->n_bits / 8u - n) { r->err = 1; return NULL; }
    r->pos = (start + n) * 8u;
    return r->p + start;
}

static float word_f(uint32_t w) { float f; memcpy(&f, &w, sizeof f); return f; }
static uint32_t sext(uint32_t w, uint32_t n) { if (n >= 32) return w; uint32_t sh = 32u - n; return (uint32_t)((int32_t)(w << sh) >> sh); }


/* net::entity table: kind 0 bits, 1 signed bits, 2 fixed point (bits, step = 1/arg), 3 angle in 16 bits */
#define EF_COUNT 74
typedef struct { uint8_t kind, bits; uint8_t div; } EntField;
static EntField ent_field(unsigned i)
{
    if (i == 0) return (EntField){ 0, 4, 0 };
    if (i <= 3 || (i >= 39 && i <= 41)) return (EntField){ 2, 22, 16 };
    if ((i >= 4 && i <= 6) || i == 30 || i == 31 || (i >= 70 && i <= 72)) return (EntField){ 3, 16, 0 };
    if (i >= 13 && i <= 15) return (EntField){ 2, 17, 4 };
    switch (i) {
    case 7: return (EntField){ 0, 24, 0 };
    case 8: case 9: return (EntField){ 0, 32, 0 };
    case 10: case 12: case 45: return (EntField){ 0, 10, 0 };
    case 11: return (EntField){ 0, 9, 0 };
    case 16: case 46: case 73: return (EntField){ 0, 4, 0 };
    case 17: return (EntField){ 0, 21, 0 };
    case 18: return (EntField){ 0, 6, 0 };
    case 20: return (EntField){ 1, 8, 0 };
    case 32: case 33: return (EntField){ 0, 16, 0 };
    case 42: return (EntField){ 0, 20, 0 };
    case 44: return (EntField){ 0, 2, 0 };
    default: break;
    }
    if (i >= 47 && i <= 50) return (EntField){ 0, 32, 0 };
    if (i >= 51 && i <= 69) return (EntField){ 0, 18, 0 };
    return (EntField){ 0, 8, 0 };   /* 19, 21-29, 34-38, 43 */
}

static int read_ent_list(Session *s, BR *r, int keep)
{
    uint32_t last = 0, total = 0;
    if (keep) { memcpy(s->prev_ents, s->ents, sizeof s->ents); s->n_prev = s->n_ents; s->n_ents = 0; s->n_blasts = 0; }
    for (;;) {
        uint32_t gap = br_uvar(r);
        if (r->err) return 0;
        if (gap == 0) break;
        last += gap;
        if (last > 1024u) return 0;
        if (br_bits(r, 1)) continue;                    /* a removal cannot occur against the empty base */
        uint32_t w[EF_COUNT];
        memset(w, 0, sizeof w);
        uint32_t count = br_bits(r, 7);
        if (r->err || count > EF_COUNT) return 0;
        for (uint32_t i = 0; i < count; i++) {
            if (!br_bits(r, 1)) continue;
            EntField f = ent_field(i);
            uint32_t v;
            if (f.kind == 0) v = br_bits(r, f.bits);
            else if (f.kind == 1) v = sext(br_bits(r, f.bits), f.bits);
            else if (f.kind == 2) { float x = (float)(int32_t)sext(br_bits(r, f.bits), f.bits) / (float)f.div; memcpy(&v, &x, sizeof v); }
            else { float x = (float)br_bits(r, 16) * (360.0f / 65536.0f); memcpy(&v, &x, sizeof v); }
            w[i] = v;
        }
        if (r->err) return 0;
        total++;
        if (keep) {
            uint32_t et = w[0];
            if ((et == 1 || et == 2 || et == 3 || et == 11) && s->n_ents < SESSION_ENTS) {
                struct SessEnt *e = &s->ents[s->n_ents++];
                e->num = (uint16_t)(last - 1); e->etype = (uint8_t)et; e->model = (uint16_t)w[10]; e->client = (uint16_t)w[12];
                for (int k = 0; k < 3; k++) e->origin[k] = word_f(w[1 + k]);
                e->yaw = word_f(w[5]);
                e->eflags = w[7]; e->pm_flags = w[17]; e->weapon_state = (uint8_t)w[18];
                for (int k = 0; k < 3; k++) e->velocity[k] = word_f(w[13 + k]);
            }
            const int what = et == 4 ? 1 : (et == 6 && w[21] == 0x81u) ? 2 : (et == 0 && (w[7] & 0x10000u)) ? 3 : 0;
            if (what && s->n_blasts < SESSION_BLASTS) {
                struct SessBlast *b = &s->blasts[s->n_blasts++];
                b->num = (uint16_t)(last - 1); b->what = (uint8_t)what; b->weapon = (uint16_t)w[11]; b->seq = (uint8_t)w[23]; b->client = (uint16_t)w[12];
                b->start = (int32_t)w[8];
                for (int k = 0; k < 3; k++) { b->origin[k] = word_f(w[1 + k]); b->velocity[k] = word_f(w[13 + k]); }
            }
        }
    }
    if (keep) s->ents_total = total; else s->actors_total = total;
    return 1;
}


/* net::ui hud element: 39 fields. kind 0 bits(n), 1 float (13-bit small-int shortcut else 32 bits) */
static int read_hud_list(Session *s, BR *r)
{
    s->n_hud = 0;
    static const uint8_t W[39] = { 4,0,0,0,10,0,3,4,6,32,32,32,32,10,16,16,10,10,16,16,32,32,0,0,4,6,32,32,32,32,0,10,0,32,32,32,32,32,4 };
    uint32_t last = 0, total = 0;
    for (;;) {
        uint32_t gap = br_uvar(r);
        if (r->err) return 0;
        if (gap == 0) break;
        last += gap;
        if (last > 1024u) return 0;
        if (br_bits(r, 1)) continue;
        uint32_t count = br_bits(r, 6);
        if (r->err || count > 39u) return 0;
        uint32_t hw[39];
        memset(hw, 0, sizeof hw);
        for (uint32_t i = 0; i < count; i++) {
            if (!br_bits(r, 1)) continue;
            if (W[i]) hw[i] = br_bits(r, W[i]);
            else if (br_bits(r, 1)) { float f = (float)((int32_t)br_bits(r, 13) - 4096); memcpy(&hw[i], &f, 4); }
            else hw[i] = br_bits(r, 32);
        }
        if (r->err) return 0;
        total++;
        if (hw[0] == 6u && s->hit_mat && hw[16] == s->hit_mat && hw[12] && (int32_t)hw[11] != s->hit_start) {   /* a new fade of the hitmarker */
            s->hit_start = (int32_t)hw[11];
            s->hit_ms = (int32_t)hw[12];
            s->hit_seq++;
        }
        if (s->n_hud < SESSION_HUD) {
            struct SessHud *e = &s->hud[s->n_hud++];
            e->kind = (uint8_t)hw[0]; e->x = word_f(hw[1]); e->y = word_f(hw[2]); e->z = word_f(hw[3]); e->font_scale = word_f(hw[5]);
            e->align_org = (uint8_t)hw[7]; e->align_screen = (uint8_t)hw[8];
            for (int k = 0; k < 4; k++) e->color[k] = (uint8_t)(hw[9] >> (8 * k));
            e->label = (uint16_t)hw[13]; e->text = (uint16_t)hw[31]; e->value = word_f(hw[30]); e->time = (int32_t)hw[28];
            e->fx_birth = (int32_t)hw[34]; e->fx_decay_at = (uint16_t)hw[36]; e->fx_decay_ms = (uint16_t)hw[37];
        }
    }
    s->hud_count = total;
    return 1;
}

static int read_objectives(Session *s, BR *r)
{
    uint32_t active = 0;
    for (int o = 0; o < 16; o++) {
        if (!br_bits(r, 1)) continue;
        uint32_t count = br_bits(r, 3), state = 0;
        if (r->err || count > 6u) return 0;
        for (uint32_t i = 0; i < count; i++) {
            if (!br_bits(r, 1)) continue;
            if (i == 0) state = br_bits(r, 2);
            else if (i <= 3) (void)br_bits(r, 22);
            else (void)br_bits(r, 10);
        }
        if (r->err) return 0;
        if (state == 1 || state == 3) active++;
    }
    s->obj_active = active;
    return 1;
}

/* snapshot header + player-state delta against the zero state (delta 0). Returns 1 and fills the session on success. */
static int read_snapshot_ps(Session *s, BR *r)
{
    uint32_t num = br_bits(r, 32);
    uint32_t delta = br_bits(r, 6);
    if (r->err || delta != 0) return 0;                 /* a delta would need the older snapshot; we never ack one */
    int32_t time = (int32_t)br_bits(r, 32);
    uint32_t count = br_bits(r, 7);                      /* bits needed to count PSF_COUNT entries */
    if (r->err || count > PSF_COUNT) return 0;
    uint32_t w[PSF_COUNT];
    memset(w, 0, sizeof w);
    {   /* the base is the server's default player state, not all zeroes: a field at its default is not sent */
        const float stand = 60.0f, one = 1.0f;
        memcpy(&w[PSF_VIEW_HEIGHT_CURRENT], &stand, sizeof stand);
        memcpy(&w[PSF_MOVE_SPEED_SCALE_MULTIPLIER], &one, sizeof one);
        w[PSF_SPEED] = 190u;
        w[PSF_GROUND_ENTITY_NUM] = 1023u;   /* none */
    }
    for (uint32_t i = 0; i < count; i++) {
        if (!br_bits(r, 1)) continue;
        uint32_t v;
        switch (PS_FIELDS[i].kind) {
        case PSK_FLOAT:
            if (br_bits(r, 1)) { float f = (float)((int32_t)br_bits(r, 13) - 4096); memcpy(&v, &f, sizeof v); }
            else v = br_bits(r, 32);
            break;
        case PSK_SBITS: v = sext(br_bits(r, PS_FIELDS[i].bits), PS_FIELDS[i].bits); break;
        default: v = br_bits(r, PS_FIELDS[i].bits); break;
        }
        w[i] = v;
    }
    if (r->err) return 0;
    s->snap_num = num;
    s->prev_snap_time = s->snap_time;
    s->snap_time = time;
    for (int k = 0; k < 3; k++) {
        s->origin[k] = word_f(w[PSF_ORIGIN_0 + k]);
        s->velocity[k] = word_f(w[PSF_VELOCITY_0 + k]);
        s->viewangles[k] = word_f(w[PSF_VIEWANGLES_0 + k]);
        s->delta_angles[k] = word_f(w[PSF_DELTA_ANGLES_0 + k]);
    }
    s->health = (int32_t)w[PSF_HEALTH];
    s->damage_event = w[PSF_DAMAGE_EVENT];
    s->damage_count = w[PSF_DAMAGE_COUNT];
    s->damage_yaw = w[PSF_DAMAGE_YAW];
    s->damage_pitch = w[PSF_DAMAGE_PITCH];
    s->client_num = w[PSF_CLIENT_NUM];
    s->ps_weapon = w[PSF_WEAPON];
    s->ads_frac = word_f(w[PSF_WEAPON_POS_FRAC]);
    s->bob_cycle = (uint8_t)w[PSF_BOB_CYCLE];
    s->hold_breath = word_f(w[PSF_HOLD_BREATH_SCALE]);
    s->feel_ok = 1;
    s->weapon_state = w[PSF_WEAPON_STATE];
    s->weap_flags = w[PSF_WEAPON_FLAGS];
    s->perks = w[PSF_PERKS];
    for (int k = 0; k < 4; k++) { s->slot_type[k] = (uint8_t)w[PSF_ACTION_SLOT_TYPE_0 + k]; s->slot_param[k] = (uint16_t)w[PSF_ACTION_SLOT_PARAM_0 + k]; }
    s->view_height = word_f(w[PSF_VIEW_HEIGHT_CURRENT]);
    s->command_time = (int32_t)w[PSF_COMMAND_TIME];
    s->pm_type = w[PSF_PM_TYPE];
    s->pm_flags = w[PSF_PM_FLAGS];
    s->ground_entity = w[PSF_GROUND_ENTITY_NUM];
    s->jump_time = (int32_t)w[PSF_JUMP_TIME];
    s->speed = (int32_t)w[PSF_SPEED];
    s->old_velocity[0] = word_f(w[PSF_OLD_VELOCITY_0]);
    s->old_velocity[1] = word_f(w[PSF_OLD_VELOCITY_1]);
    s->move_speed_scale = word_f(w[PSF_MOVE_SPEED_SCALE_MULTIPLIER]);
    s->sprint_up_required = (int32_t)w[PSF_SPRINT_STATE_SPRINT_BUTTON_UP_REQUIRED];
    s->sprint_delay = (int32_t)w[PSF_SPRINT_STATE_SPRINT_DELAY];
    s->sprint_start = (int32_t)w[PSF_SPRINT_STATE_LAST_SPRINT_START];
    s->sprint_end = (int32_t)w[PSF_SPRINT_STATE_LAST_SPRINT_END];
    s->sprint_start_max = (int32_t)w[PSF_SPRINT_STATE_SPRINT_START_MAX_LENGTH];
    {   /* the inventory words (sparse), then the entity list and the actor list */
        uint32_t at = 0, guard = 0;
        memset(s->inv_owned, 0, sizeof s->inv_owned); memset(s->inv_ammo, 0, sizeof s->inv_ammo); memset(s->inv_clip, 0, sizeof s->inv_clip); s->inv_selected = 0;   /* every snapshot is against the zero base and sends only non-zero words: what is absent is zero */
        for (;;) {
            uint32_t gap = br_uvar(r);
            if (r->err) return 1;
            if (gap == 0) break;
            at += gap;
            const uint32_t ivar = br_uvar(r);   /* ivar: zigzag */
            const int32_t val = (int32_t)(ivar >> 1) ^ -(int32_t)(ivar & 1u);
            {   /* PlayerWeapons::to_words: 24 set words, ammo[128], clip[128], ... (word index = at - 1) */
                const uint32_t wi = at - 1u;
                if (wi >= 24u && wi < 24u + 128u) s->inv_ammo[wi - 24u] = val;
                else if (wi >= 24u + 128u && wi < 24u + 256u) s->inv_clip[wi - 24u - 128u] = val;
                else if (wi < 8u) s->inv_owned[wi] = (uint32_t)val;   /* the owned-weapon bitset (the first set; two words per 64 bits) */
                else if (wi == 24u + 256u + 64u) s->inv_selected = (uint32_t)val & 0xffffu;
            }
            if (++guard > 1024u || at > 4096u) { s->ents_bad++; return 1; }
        }
        if (read_ent_list(s, r, 1) && read_ent_list(s, r, 0)) s->ents_ok++;
        else { s->ents_bad++; return 1; }
        if (read_hud_list(s, r) && read_objectives(s, r)) {
            s->follow = (int)br_bits(r, 1);
            if (s->follow) { for (int k = 0; k < 4; k++) (void)br_uvar(r); (void)br_uvar(r); }
            if (r->err) s->ui_bad++; else s->ui_ok++;
        } else s->ui_bad++;
    }
    return 1;
}

void session_init(Session *s, uint16_t qport)
{
    memset(s, 0, sizeof *s);
    s->qport = qport;
}

#define REL_WINDOW 512u

/* Picks out what the join flow needs from a server command: sv_serverid inside the system-info configstring, and openmenu. */

/* One quoted token of a command: the unescaped text into out; returns its length or -1 at the end. */
static int cmd_token(const char *t, uint32_t len, uint32_t *pos, char *out, uint32_t cap)
{
    uint32_t i = *pos;
    while (i < len && t[i] == ' ') i++;
    if (i >= len || t[i] != '"') return -1;
    i++;
    uint32_t n = 0;
    while (i < len && t[i] != '"') {
        if (t[i] == 0x5c && i + 1 < len && (t[i + 1] == 0x5c || t[i + 1] == '"')) i++;
        if (n + 1 < cap) out[n++] = t[i];
        i++;
    }
    if (i >= len) return -1;
    out[n] = 0;
    *pos = i + 1;
    return (int)n;
}

void session_configstring(Session *s, int idx, const char *v)
{
    if (idx == 4 || idx == 5 || idx == 11) {
        int val = 0, neg = 0; const char *q = v;
        if (*q == '-') { neg = 1; q++; }
        while (*q >= '0' && *q <= '9') val = val * 10 + (*q++ - '0');
        if (neg) val = -val;
        if (idx == 4) s->score_allies = val; else if (idx == 5) s->score_axis = val; else s->game_end_ms = val;
    }
    if (idx >= 2002 && idx < 2002 + 256 && strcmp(v, "damage_feedback") == 0) s->hit_mat = (uint32_t)(idx - 2002);
    if (idx >= 309 && idx < 309 + 512) { snprintf(s->loc[idx - 309], sizeof s->loc[0], "%.39s", v); }
    if (idx >= 2315 && idx < 2315 + SESSION_CLIENTS) {   /* client info: n\name\t\team...; an empty string frees the slot */
        char *out = s->names[idx - 2315];
        const char *p = v;
        size_t k = 0;
        if (*p == 'n' && p[1] == 0x5c) {
            p++;
            while (*p == 0x5c) p++;
            while (*p && *p != 0x5c && k + 1 < sizeof s->names[0]) out[k++] = *p++;
        }
        out[k] = 0;
        s->team[idx - 2315] = 0;
        for (const char *q = v; q[0] && q[1] && q[2] && q[3]; q++)   /* the field `\t\<team>` */
            if (q[0] == 0x5c && q[1] == 't' && q[2] == 0x5c) { s->team[idx - 2315] = (uint8_t)(q[3] - '0'); break; }
    }
}

static void note_configstrings(Session *s, const char *t, uint32_t len)
{
    uint32_t pos = 3;
    char a[16], v[48];
    for (;;) {
        if (cmd_token(t, len, &pos, a, sizeof a) < 0) return;
        int vl = cmd_token(t, len, &pos, v, sizeof v);
        if (vl < 0) return;
        int idx = 0;
        for (const char *p = a; *p >= '0' && *p <= '9' && idx < 100000; p++) idx = idx * 10 + (*p - '0');
        session_configstring(s, idx, v);
    }
}

/* `scores "start" "total" "axis" "allies" "limit" "row"...`, a row being client,score,ping,deaths,kills,assists,icon,team,state */
static void note_scores(Session *s, const char *t, uint32_t len)
{
    uint32_t pos = 6;
    char w[64];
    int start = -1;
    for (int i = 0; i < 5; i++) {
        if (cmd_token(t, len, &pos, w, sizeof w) < 0) return;
        if (i == 0 && w[0] >= '0' && w[0] <= '9') {
            start = 0;
            for (const char *p = w; *p >= '0' && *p <= '9'; p++) start = start * 10 + (*p - '0');
        }
    }
    if (start == 0) s->n_scores = 0;
    while (s->n_scores < SESSION_SCORES && cmd_token(t, len, &pos, w, sizeof w) >= 0) {
        int32_t f[9] = { 0 };
        const char *p = w;
        int n = 0;
        for (; n < 9; n++) {
            int neg = *p == '-';
            if (neg) p++;
            if (*p < '0' || *p > '9') break;
            while (*p >= '0' && *p <= '9') f[n] = f[n] * 10 + (*p++ - '0');
            if (neg) f[n] = -f[n];
            if (*p == ',') p++;
        }
        if (n < 9) return;
        const uint32_t r = s->n_scores++;
        s->scores[r].client = (uint16_t)f[0]; s->scores[r].score = f[1]; s->scores[r].ping = f[2]; s->scores[r].deaths = f[3];
        s->scores[r].kills = f[4]; s->scores[r].assists = f[5]; s->scores[r].team = f[7];
    }
}

/* `obit "killer" "victim" "weapon" "means" "headshot"` */
static void note_obituary(Session *s, const char *t, uint32_t len)
{
    uint32_t pos = 5;
    char w[5][32];
    for (int i = 0; i < 5; i++)
        if (cmd_token(t, len, &pos, w[i], sizeof w[i]) < 0) return;
    unsigned id[2] = { 0, 0 };
    for (int i = 0; i < 2; i++)
        for (const char *p = w[i]; *p >= '0' && *p <= '9' && id[i] < 65535u; p++) id[i] = id[i] * 10u + (unsigned)(*p - '0');
    const uint32_t k = s->kill_seq % SESSION_KILLS;
    s->kills[k].killer = (uint16_t)id[0];
    s->kills[k].victim = (uint16_t)id[1];
    s->kills[k].weapon = 0;
    s->kills[k].headshot = (uint8_t)(w[4][0] == '1');
    s->kills[k].melee = (uint8_t)(strcmp(w[3], "MOD_MELEE") == 0);
    s->kill_seq++;
}

static void note_command(Session *s, const char *t, uint32_t len)
{
    static const char KEY[] = "sv_serverid";
    if (len > 3 && memcmp(t, "cs ", 3) == 0) {
        note_configstrings(s, t, len);
        for (uint32_t i = 0; i + sizeof KEY < len; i++) {
            if (memcmp(t + i, KEY, sizeof KEY - 1) == 0 && t[i + sizeof KEY - 1] == 0x5c) {
                uint32_t j = i + (uint32_t)sizeof KEY;
                while (j < len && t[j] == 0x5c) j++;   /* the server escapes the separator, so a run of backslashes */
                int v = 0, any = 0;
                while (j < len && t[j] >= '0' && t[j] <= '9') { v = v * 10 + (t[j] - '0'); j++; any = 1; }
                if (any) { s->server_id = v; s->have_server_id = 1; }
                break;
            }
        }
    } else if (len > 5 && memcmp(t, "obit ", 5) == 0) {
        note_obituary(s, t, len);
    } else if (len > 7 && memcmp(t, "scores ", 7) == 0) {
        note_scores(s, t, len);
    } else if (len > 11 && memcmp(t, "shellshock ", 11) == 0) {
        uint32_t pos = 11;
        char name[32], ms[16];
        if (cmd_token(t, len, &pos, name, sizeof name) < 0 || cmd_token(t, len, &pos, ms, sizeof ms) < 0) return;
        int v = 0;
        for (const char *p = ms; *p >= '0' && *p <= '9' && v < 100000; p++) v = v * 10 + (*p - '0');
        s->shock_kind = !name[0] || !v ? 0 : strstr(name, "flash") ? 1 : strstr(name, "concussion") ? 2 : 3;
        s->shock_ms = v;
        s->shock_seq++;
    } else if (len > 5 && memcmp(t, "map \"", 5) == 0) {
        uint32_t j = 5, k = 0;
        while (j < len && t[j] != '"' && k < sizeof s->map_name - 1u) s->map_name[k++] = t[j++];
        s->map_name[k] = 0;
        s->map_seq++;
    } else if (len > 10 && memcmp(t, "openmenu \"", 10) == 0) {
        uint32_t j = 10, k = 0;
        while (j < len && t[j] != '"' && k < sizeof s->open_menu - 1u) s->open_menu[k++] = t[j++];
        s->open_menu[k] = 0;
        s->menu_seq++;
    }
}

int session_on_message(Session *s, const uint8_t *msg, uint32_t len)
{
    BR r = { msg, len * 8u, 0, 0 };
    uint32_t ack = br_bits(&r, 32);            /* the server has taken our commands up to and including this number */
    {
        uint32_t k = ack - s->out_acked;
        if (k != 0 && k <= s->out_pending) {
            memmove(&s->out_cmd[0], &s->out_cmd[k], sizeof s->out_cmd[0] * (s->out_pending - k));
            s->out_pending -= k;
            s->out_acked = ack;
        }
    }
    uint32_t first = br_bits(&r, 32);
    uint32_t n = br_uvar(&r);
    if (r.err || n > REL_WINDOW) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t sl = br_uvar(&r);
        const uint8_t *b = br_bytes(&r, sl);
        if (r.err) return 0;
        if (first + i == s->rel_received + 1u) {
            s->rel_received++;
            s->cmds_taken++;
            uint32_t k = sl < SESSION_CMD_MAX - 1u ? sl : SESSION_CMD_MAX - 1u;
            memcpy(s->last_cmd, b, k);
            s->last_cmd[k] = 0;
            note_command(s, (const char *)b, sl);
            if (s->on_cmd) s->on_cmd((const char *)b, sl);
        }
    }
    s->messages++;
    s->snapshot_seen = (int)br_bits(&r, 1);
    if (s->snapshot_seen && !r.err) {
        if (read_snapshot_ps(s, &r)) s->snaps_ok++;
        else s->snaps_bad++;
    }
    return 1;
}

/* net::usercmd: every field but the time as a delta table (20 fields). kind: 0 bits, 1 signed bits, 2 float */
#define UC_FIELDS 20
static const struct { uint8_t kind, bits; } UC_TABLE[UC_FIELDS] = {
    { 0, 24 }, { 0, 16 }, { 0, 16 }, { 0, 16 }, { 1, 8 }, { 1, 8 }, { 0, 8 }, { 0, 8 }, { 1, 8 }, { 1, 8 }, { 1, 8 },
    { 2, 0 }, { 2, 0 }, { 2, 0 }, { 2, 0 }, { 2, 0 }, { 2, 0 }, { 0, 8 }, { 1, 8 }, { 1, 8 },
};
static uint32_t f_word(float f) { uint32_t w; memcpy(&w, &f, sizeof w); return w; }
static void uc_words(const UserCmd *c, uint32_t w[UC_FIELDS])
{
    w[0] = (uint32_t)c->buttons; w[1] = (uint32_t)c->angles[0]; w[2] = (uint32_t)c->angles[1]; w[3] = (uint32_t)c->angles[2];
    w[4] = (uint32_t)(int32_t)c->forwardmove; w[5] = (uint32_t)(int32_t)c->rightmove; w[6] = c->weapon; w[7] = c->offhand_index;
    w[8] = (uint32_t)(int32_t)c->upmove; w[9] = (uint32_t)(int32_t)c->pitchmove; w[10] = (uint32_t)(int32_t)c->yawmove;
    w[11] = f_word(c->gun_pitch); w[12] = f_word(c->gun_yaw); w[13] = f_word(c->gun_offset[0]); w[14] = f_word(c->gun_offset[1]);
    w[15] = f_word(c->gun_offset[2]); w[16] = f_word(c->melee_charge_yaw); w[17] = c->melee_charge_dist;
    w[18] = (uint32_t)(int32_t)c->selected_location[0]; w[19] = (uint32_t)(int32_t)c->selected_location[1];
}
static uint32_t uc_canon(unsigned i, uint32_t w)
{
    uint32_t n = UC_TABLE[i].bits;
    if (UC_TABLE[i].kind == 0) return n >= 32 ? w : (w & ((1u << n) - 1u));
    if (UC_TABLE[i].kind == 1) return sext(w, n);
    return w;
}
static void write_cmd(BW *w, const UserCmd *prev, const UserCmd *c)
{
    uint32_t a[UC_FIELDS], b[UC_FIELDS];
    uc_words(prev, a);
    uc_words(c, b);
    bw_ivar(w, (int32_t)((uint32_t)c->server_time - (uint32_t)prev->server_time));
    uint32_t count = 0;
    for (uint32_t i = 0; i < UC_FIELDS; i++) if (uc_canon(i, a[i]) != uc_canon(i, b[i])) count = i + 1;
    bw_bits(w, count, 5);   /* bits for a table of 20 */
    for (uint32_t i = 0; i < count; i++) {
        if (uc_canon(i, a[i]) == uc_canon(i, b[i])) { bw_bits(w, 0, 1); continue; }
        bw_bits(w, 1, 1);
        if (UC_TABLE[i].kind == 2) {
            float f; memcpy(&f, &b[i], sizeof f);
            int32_t iv = (f > -4097.0f && f < 4097.0f) ? (int32_t)f : 0x7fffffff;
            float back = (float)iv;
            if (iv >= -4096 && iv < 4096 && f_word(back) == b[i]) { bw_bits(w, 1, 1); bw_bits(w, (uint32_t)(iv + 4096), 13); }
            else { bw_bits(w, 0, 1); bw_u32(w, b[i]); }
        } else {
            bw_bits(w, b[i], UC_TABLE[i].bits);
        }
    }
}

int session_command(Session *s, const char *text)
{
    if (s->out_pending >= SESSION_OUT_MAX) return 0;
    size_t n = strlen(text);
    if (n > SESSION_CMD_MAX - 1) n = SESSION_CMD_MAX - 1;
    memcpy(s->out_cmd[s->out_pending], text, n);
    s->out_cmd[s->out_pending][n] = 0;
    s->out_pending++;
    return 1;
}

#define LUNGE_RANGE 128.0f   /* aim_automelee_range */
#define LUNGE_NEAR 56.0f     /* closer than this a swing connects as it is */
#define LUNGE_CONE 30.0f     /* degrees either side of the view */

int session_melee_target(const Session *s, float yaw, float *charge_yaw, uint8_t *charge_dist)
{
    const unsigned mine = s->client_num < SESSION_CLIENTS ? s->team[s->client_num] : 0u;
    float best = LUNGE_RANGE + 1.0f, best_yaw = 0.0f;
    for (uint32_t i = 0; i < s->n_ents; i++) {
        const struct SessEnt *e = &s->ents[i];
        if (e->etype != 1 || e->num == s->client_num) continue;
        if ((mine == 1u || mine == 2u) && e->client < SESSION_CLIENTS && s->team[e->client] == mine) continue;
        const float dx = e->origin[0] - s->origin[0], dy = e->origin[1] - s->origin[1], dz = e->origin[2] - s->origin[2];
        const float d = sqrtf(dx * dx + dy * dy);
        if (d >= best || dz > 60.0f || dz < -60.0f) continue;
        const float to = atan2f(dy, dx) * 57.29578f;
        float off = fmodf(to - yaw, 360.0f);
        if (off > 180.0f) off -= 360.0f;
        if (off < -180.0f) off += 360.0f;
        if (off > LUNGE_CONE || off < -LUNGE_CONE) continue;
        best = d;
        best_yaw = to;
    }
    if (best > LUNGE_RANGE || best < LUNGE_NEAR) return 0;   /* nothing in reach, or already there */
    *charge_yaw = best_yaw;
    *charge_dist = (uint8_t)best;
    return 1;
}

void session_push_cmd(Session *s, const UserCmd *c)
{
    if (s->n_cmds == SESSION_REDUNDANT) { memmove(&s->cmds[0], &s->cmds[1], sizeof(UserCmd) * (SESSION_REDUNDANT - 1)); s->n_cmds--; }
    s->cmds[s->n_cmds++] = *c;
    s->next_cmd++;   /* numbering starts at 1: next_cmd is the number of the newest */
}

uint32_t session_build(const Session *s, uint8_t *out, uint32_t cap)
{
    BW w = { out, cap, 0, 0, 0 };
    if (cap) memset(out, 0, cap);
    bw_u16(&w, s->qport);
    bw_u32(&w, s->rel_received);   /* what we have taken of the server's commands */
    bw_u32(&w, s->out_acked + 1u); /* our reliable block: every unacknowledged command, oldest first */
    bw_uvar(&w, s->out_pending);
    for (uint32_t i = 0; i < s->out_pending; i++) bw_string(&w, s->out_cmd[i]);
    bw_u32(&w, 0);                 /* snapshot ack: 0 = send full snapshots */
    bw_u32(&w, s->n_cmds ? s->next_cmd : 0u);   /* newest usercmd number */
    bw_bits(&w, s->n_cmds, 5);
    UserCmd prev;
    memset(&prev, 0, sizeof prev);
    for (uint32_t i = 0; i < s->n_cmds; i++) { write_cmd(&w, &prev, &s->cmds[i]); prev = s->cmds[i]; }
    bw_bits(&w, 0, 2);             /* voice frames */
    return w.overflow ? 0u : w.bytes;
}
