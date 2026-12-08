/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/hud.h"

#include <stdio.h>
#include <string.h>

#include <gsInline.h>

#include "ui/art.h"
#include "ui/progress.h"

#define Z 0xFFFF
#define SAFE 24                /* kept clear of a television's cut-off edge */
#define RGBA(r, g, b, a) GS_SETREG_RGBAQ(r, g, b, a, 0)
#define WHITE RGBA(0x78, 0x78, 0x78, 0x80)    /* text and icons: 0x80 draws the art as it is */
#define DIM RGBA(0x50, 0x50, 0x50, 0x80)
#define GOLD RGBA(0x80, 0x68, 0x18, 0x80)
#define GREEN RGBA(0x30, 0x80, 0x38, 0x80)
#define RED RGBA(0x80, 0x38, 0x28, 0x80)
#define PANEL RGBA(0, 0, 0, 0x38)

static const char *g_names;
static size_t g_names_len;

void hud_set_weapons(const char *names, size_t len) { g_names = names; g_names_len = len; }

void hud_weapon_name(unsigned n, char *out, size_t cap)
{
    out[0] = 0;
    size_t at = 0;
    for (unsigned number = 1; at < g_names_len; number++) {
        size_t end = at;
        while (end < g_names_len && g_names[end] != '\n' && g_names[end] != '\r') end++;
        if (number == n) { snprintf(out, cap, "%.*s", (int)(end - at), g_names + at); return; }
        while (end < g_names_len && (g_names[end] == '\n' || g_names[end] == '\r')) end++;
        at = end;
    }
}

/* The base weapon of a name: "gl_m4_mp" and "m4_acog_mp" are both "m4". */
static void base_of(const char *name, char *ref, size_t cap)
{
    if (strncmp(name, "gl_", 3) == 0) name += 3;
    size_t n = 0;
    while (name[n] && name[n] != '_' && n + 1 < cap) n++;
    memcpy(ref, name, n);
    ref[n] = 0;
}

/* The icon of weapon number n. */
static int weapon_sprite(unsigned n, char *out, size_t cap)
{
    char name[40], ref[24];
    hud_weapon_name(n, name, sizeof name);
    if (!name[0]) return 0;
    base_of(name, ref, sizeof ref);
    if (strcmp(ref, "frag") == 0) snprintf(out, cap, "w:frag");
    else if (strcmp(ref, "flash") == 0 || strcmp(ref, "concussion") == 0 || strcmp(ref, "smoke") == 0) snprintf(out, cap, "w:stun");
    else snprintf(out, cap, "w:%s", ref);
    return art_has(out);
}

static void right_text(GSGLOBAL *gs, int font, int right, int y, u64 rgba, const char *s)
{
    art_shadow_text(gs, font, right - art_text_width(font, s), y, rgba, s);
}

static void centre_text(GSGLOBAL *gs, int font, int centre, int y, u64 rgba, const char *s)
{
    art_shadow_text(gs, font, centre - art_text_width(font, s) / 2, y, rgba, s);
}

/* The two sides of this level: the server precaches their names, which tells British and Russian from American and
 * Arab. ally is 1 for the allied side. */
static void side(const Session *s, int ally, const char **icon, const char **name)
{
    int british = 0;
    for (unsigned i = 0; i < 512u && !british; i++) british = strstr(s->loc[i], "SAS_NAME") != NULL || strstr(s->loc[i], "SAS_WIN") != NULL;
    if (ally) { *icon = british ? "team:sas" : "team:allies"; *name = british ? "S.A.S." : "Marines"; }
    else { *icon = british ? "team:russian" : "team:axis"; *name = british ? "Spetsnaz" : "OpFor"; }
}

static int team_mode(const Session *s, const char *gametype)
{
    if (strcmp(gametype, "dm") == 0) return 0;
    if (gametype[0]) return 1;
    return s->score_allies != 0 || s->score_axis != 0;
}

static const char *mode_name(const char *g)
{
    static const char *const names[][2] = { { "dm", "Free-for-all" }, { "war", "Team Deathmatch" }, { "sd", "Search and Destroy" },
                                            { "dom", "Domination" }, { "sab", "Sabotage" }, { "koth", "Headquarters" } };
    for (unsigned i = 0; i < 6; i++)
        if (strcmp(g, names[i][0]) == 0) return names[i][1];
    return g;
}

/* Our own row's score and the best of the others, from the last scoreboard. */
static void ffa_scores(const Session *s, int *mine, int *best)
{
    *mine = *best = 0;
    for (uint32_t i = 0; i < s->n_scores; i++) {
        const int v = (int)s->scores[i].score;
        if (s->scores[i].client == s->client_num) *mine = v;
        else if (v > *best) *best = v;
    }
}

/* Top centre: the clock, with the score as the game mode counts it on either side. */
static void top_bar(GSGLOBAL *gs, const HudState *h)
{
    const Session *s = h->s;
    const int cx = (int)gs->Width / 2, y = 12;
    char t[24];
    art_rect(gs, (float)(cx - 132), (float)y, (float)(cx + 132), (float)(y + 30), PANEL);
    if (h->time_left >= 0) {
        snprintf(t, sizeof t, "%d:%02d", (int)(h->time_left / 60000), (int)((h->time_left / 1000) % 60));
        centre_text(gs, ART_BIG, cx, y + 2, h->time_left < 30000 ? RED : WHITE, t);
    }
    if (team_mode(s, h->gametype)) {
        const unsigned mine = s->client_num < SESSION_CLIENTS ? s->team[s->client_num] : 0u;
        const int ally_left = mine != 1u;   /* our own side on the left */
        for (int k = 0; k < 2; k++) {
            const int ally = k == 0 ? ally_left : !ally_left;
            const char *icon, *name;
            side(s, ally, &icon, &name);
            snprintf(t, sizeof t, "%d", (int)(ally ? s->score_allies : s->score_axis));
            const u64 colour = k == 0 ? GREEN : RED;
            if (k == 0) {
                if (!art_sprite(gs, icon, (float)(cx - 128), (float)(y + 1), 28.0f, 28.0f, WHITE))
                    art_shadow_text(gs, ART_NORMAL, cx - 126, y + 7, colour, name);
                right_text(gs, ART_BIG, cx - 48, y + 2, colour, t);
            } else {
                if (!art_sprite(gs, icon, (float)(cx + 100), (float)(y + 1), 28.0f, 28.0f, WHITE))
                    right_text(gs, ART_NORMAL, cx + 126, y + 7, colour, name);
                art_shadow_text(gs, ART_BIG, cx + 48, y + 2, colour, t);
            }
        }
    } else {
        int mine, best;
        ffa_scores(s, &mine, &best);
        art_shadow_text(gs, ART_NORMAL, cx - 124, y + 7, GREEN, "YOU");
        snprintf(t, sizeof t, "%d", mine);
        right_text(gs, ART_BIG, cx - 48, y + 2, GREEN, t);
        snprintf(t, sizeof t, "%d", best);
        art_shadow_text(gs, ART_BIG, cx + 48, y + 2, RED, t);
        right_text(gs, ART_NORMAL, cx + 124, y + 7, RED, "TOP");
    }
}

/* A strip of the compass points around the way we face (cod yaw 0 is east, 90 north). */
static void compass(GSGLOBAL *gs, const Session *s)
{
    static const char *const point[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    const int cx = (int)gs->Width / 2, y = 46;
    float heading = 90.0f - s->viewangles[1];
    while (heading < 0.0f) heading += 360.0f;
    while (heading >= 360.0f) heading -= 360.0f;
    for (int a = 0; a < 360; a += 15) {
        float d = (float)a - heading;
        if (d > 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        if (d < -62.0f || d > 62.0f) continue;
        const int x = cx + (int)(d * 2.0f);
        const int alpha = 0x80 - (int)((d < 0.0f ? -d : d) * 1.6f);
        if (a % 45 == 0) centre_text(gs, ART_NORMAL, x, y, RGBA(0x70, 0x70, 0x70, alpha), point[a / 45]);
        else art_rect(gs, (float)x, (float)(y + 5), (float)(x + 1), (float)(y + 13), RGBA(0xC0, 0xC0, 0xC0, alpha));
    }
    art_rect(gs, (float)cx, (float)(y + 18), (float)(cx + 1), (float)(y + 21), RGBA(0xE0, 0xC0, 0x40, 0x80));
}

/* Red closing in from the edges as health goes, in place of a health bar. */
static void hurt(GSGLOBAL *gs, int health, uint32_t now)
{
    if (health <= 0 || health >= 70) return;
    int a = (70 - health) * 2;
    if (a > 0x70) a = 0x70;
    if (health < 30 && ((now / 400u) & 1u)) a = a * 3 / 4;   /* a heartbeat */
    const float w = (float)gs->Width, h = (float)gs->Height, d = 70.0f;
    const u64 on = RGBA(0x90, 0, 0, a), off = RGBA(0x90, 0, 0, 0);
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_prim_quad_gouraud(gs, 0.0f, 0.0f, w, 0.0f, 0.0f, d, w, d, Z, on, on, off, off);
    gsKit_prim_quad_gouraud(gs, 0.0f, h - d, w, h - d, 0.0f, h, w, h, Z, off, off, on, on);
    gsKit_prim_quad_gouraud(gs, 0.0f, 0.0f, d, 0.0f, 0.0f, h, d, h, Z, on, off, on, off);
    gsKit_prim_quad_gouraud(gs, w - d, 0.0f, w, 0.0f, w - d, h, w, h, Z, off, on, off, on);
}

static void crosshair(GSGLOBAL *gs)
{
    const float cx = (float)gs->Width * 0.5f, cy = (float)gs->Height * 0.5f;
    const u64 c = RGBA(0xF0, 0xF0, 0xF0, 0x68);
    art_rect(gs, cx - 7.0f, cy - 1.0f, cx - 3.0f, cy + 1.0f, c);
    art_rect(gs, cx + 3.0f, cy - 1.0f, cx + 7.0f, cy + 1.0f, c);
    art_rect(gs, cx - 1.0f, cy - 7.0f, cx + 1.0f, cy - 3.0f, c);
    art_rect(gs, cx - 1.0f, cy + 3.0f, cx + 1.0f, cy + 7.0f, c);
}

/* Bottom right: the weapon, its rounds and the grenades. */
static void arms(GSGLOBAL *gs, const HudState *h)
{
    const int right = (int)gs->Width - SAFE, bottom = (int)gs->Height - SAFE;
    char t[40];
    art_rect(gs, (float)(right - 210), (float)(bottom - 30), (float)right, (float)bottom, PANEL);
    if (h->weapon) {
        char name[40], ref[24], sprite[32];
        hud_weapon_name(h->weapon, name, sizeof name);
        base_of(name, ref, sizeof ref);
        const ProgItem *item = prog_item_by_ref(ref, strlen(ref));
        if (weapon_sprite(h->weapon, sprite, sizeof sprite))
            art_sprite(gs, sprite, (float)(right - 100), (float)(bottom - 86), 96.0f, 48.0f, WHITE);
        if (item) right_text(gs, ART_NORMAL, right - 4, bottom - 48, WHITE, item->name);
    }
    if (h->clip >= 0) {
        snprintf(t, sizeof t, "/ %d", h->stock < 0 ? 0 : h->stock);
        right_text(gs, ART_NORMAL, right - 6, bottom - 22, DIM, t);
        const int w = art_text_width(ART_NORMAL, t);
        snprintf(t, sizeof t, "%d", h->clip);
        right_text(gs, ART_BIG, right - 12 - w, bottom - 28, h->clip == 0 ? RED : WHITE, t);
    }
    int x = right - 204;
    for (int k = 0; k < 2; k++) {
        const int n = k == 0 ? h->frags : h->specials;
        if (n < 0) continue;
        if (!art_sprite(gs, k == 0 ? "w:frag" : "w:stun", (float)x, (float)(bottom - 27), 24.0f, 24.0f, n ? WHITE : DIM))
            art_shadow_text(gs, ART_NORMAL, x, bottom - 22, DIM, k == 0 ? "FR" : (h->special_smoke ? "SM" : "SP"));
        snprintf(t, sizeof t, "%d", n);
        art_shadow_text(gs, ART_NORMAL, x + 26, bottom - 22, n ? WHITE : DIM, t);
        x += 46;
    }
}

/* Bottom left: how we stand, and the d-pad's items. */
static void stance(GSGLOBAL *gs, const HudState *h)
{
    const int bottom = (int)gs->Height - SAFE;
    const char *how = (h->s->pm_flags & 1u) ? "stance:prone" : (h->s->pm_flags & 2u) ? "stance:crouch" : "stance:stand";
    if (!art_sprite(gs, how, (float)SAFE, (float)(bottom - 48), 48.0f, 48.0f, WHITE))
        art_shadow_text(gs, ART_NORMAL, SAFE, bottom - 16, DIM, how + 7);
    if (h->dpad && h->dpad[0]) art_shadow_text(gs, ART_NORMAL, SAFE + 56, bottom - 18, DIM, h->dpad);
}

/* The class's perks, for a few seconds after each spawn. */
static void perks(GSGLOBAL *gs, const HudState *h)
{
    static const char *const ref[18] = { "specialty_gpsjammer", "specialty_bulletaccuracy", "specialty_fastreload", "specialty_rof",
        "specialty_holdbreath", "specialty_bulletpenetration", "specialty_grenadepulldeath", "specialty_pistoldeath", "specialty_quieter",
        "specialty_parabolic", "specialty_longersprint", "specialty_detectexplosive", "specialty_explosivedamage", "specialty_exposeenemy",
        "specialty_bulletdamage", "specialty_extraammo", "specialty_twoprimaries", "specialty_armorvest" };
    static uint32_t shown, from;
    static int was_alive;
    const int alive = h->s->health > 0;
    if (alive && (!was_alive || h->s->perks != shown)) { shown = h->s->perks; from = h->now; }
    was_alive = alive;
    if (!alive || h->now - from >= 5000u) return;
    const int right = (int)gs->Width - SAFE;
    int y = (int)gs->Height - SAFE - 220;
    for (unsigned k = 0, row = 0; k < 18u && row < 3u; k++) {
        if (!(h->s->perks & (1u << k))) continue;
        const ProgItem *item = prog_item_by_ref(ref[k], strlen(ref[k]));
        art_sprite(gs, ref[k], (float)(right - 36), (float)y, 36.0f, 36.0f, WHITE);
        if (item) right_text(gs, ART_NORMAL, right - 42, y + 10, GOLD, item->name);
        y += 40;
        row++;
    }
}

/* "+10" by the crosshair when experience comes in, and a promotion with what it unlocks. */
static void progress(GSGLOBAL *gs, const HudState *h)
{
    static int32_t last = -1, gained;
    static uint32_t gain_at, rank_at;
    static unsigned rank;
    if (last < 0 || h->xp < last) { last = h->xp; rank = prog_rank_of(h->xp); gain_at = rank_at = 0; }
    if (h->xp > last) {
        gained = (gain_at && h->now - gain_at < 1500u ? gained : 0) + (h->xp - last);
        gain_at = h->now | 1u;
        last = h->xp;
        if (prog_rank_of(h->xp) != rank) { rank = prog_rank_of(h->xp); rank_at = h->now | 1u; }
    }
    char t[64];
    const int cx = (int)gs->Width / 2, cy = (int)gs->Height / 2;
    if (gain_at && h->now - gain_at < 1500u) {
        snprintf(t, sizeof t, "+%d", (int)gained);
        centre_text(gs, ART_BIG, cx, cy - 58, GOLD, t);
    }
    const ProgRank *r = prog_rank(rank);
    if (!r || !rank_at || h->now - rank_at >= 6000u) return;
    int y = 92;
    art_sprite(gs, r->icon, (float)(cx - 24), (float)y, 48.0f, 48.0f, WHITE);
    centre_text(gs, ART_BIG, cx, y + 50, GOLD, "Promoted!");
    snprintf(t, sizeof t, "%s - Level %u", r->name, rank + 1u);
    centre_text(gs, ART_NORMAL, cx, y + 76, WHITE, t);
    y += 96;
    for (unsigned i = 0, shown = 0; i < prog_items() && shown < 3u; i++) {
        const ProgItem *it = prog_item_at(i);
        if (it->unlock != rank) continue;
        snprintf(t, sizeof t, "Unlocked: %s", it->name);
        centre_text(gs, ART_NORMAL, cx, y, DIM, t);
        y += 18;
        shown++;
    }
}

void hud_draw(GSGLOBAL *gs, const HudState *h)
{
    hurt(gs, (int)h->s->health, h->now);
    crosshair(gs);
    top_bar(gs, h);
    compass(gs, h->s);
    arms(gs, h);
    stance(gs, h);
    perks(gs, h);
    progress(gs, h);
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}

/* The kill feed: six seconds a line, with the weapon (or how it happened) between the names. */
void hud_feed(GSGLOBAL *gs, const Session *s, uint32_t now)
{
    static uint32_t at[SESSION_KILLS], seen;
    if (s->kill_seq < seen) seen = 0;   /* a new connection */
    for (; seen < s->kill_seq; seen++) at[seen % SESSION_KILLS] = now;
    int y = 76;
    const uint32_t first = s->kill_seq > SESSION_KILLS ? s->kill_seq - SESSION_KILLS : 0u;
    for (uint32_t q = first; q < s->kill_seq; q++) {
        const uint32_t k = q % SESSION_KILLS;
        if (now - at[k] > 6000u) continue;
        const unsigned a = s->kills[k].killer, v = s->kills[k].victim;
        const char *an = a < SESSION_CLIENTS && s->names[a][0] ? s->names[a] : "?";
        const char *vn = v < SESSION_CLIENTS && s->names[v][0] ? s->names[v] : "?";
        const int own = a == s->client_num || v == s->client_num;
        const int alone = a >= SESSION_CLIENTS || a == v;
        char sprite[32];
        const char *how = NULL;
        int wide = 24;
        if (s->kills[k].headshot) how = "k:headshot";
        else if (s->kills[k].melee) how = "k:melee";
        else if (alone) how = "k:suicide";
        else if (s->kills[k].weapon && weapon_sprite(s->kills[k].weapon, sprite, sizeof sprite)) { how = sprite; wide = 40; }
        else how = "k:died";
        const int width = (alone ? 0 : art_text_width(ART_NORMAL, an) + 6) + wide + 6 + art_text_width(ART_NORMAL, vn);
        art_rect(gs, (float)(SAFE - 4), (float)y, (float)(SAFE + width + 4), (float)(y + 20), own ? RGBA(0x60, 0x48, 0, 0x40) : PANEL);
        int x = SAFE;
        if (!alone) x += art_shadow_text(gs, ART_NORMAL, x, y + 2, a == s->client_num ? GOLD : WHITE, an) + 6;
        if (!art_sprite(gs, how, (float)x, (float)y, (float)wide, 20.0f, WHITE))
            art_shadow_text(gs, ART_NORMAL, x + 4, y + 2, DIM, ">");
        x += wide + 6;
        art_shadow_text(gs, ART_NORMAL, x, y + 2, v == s->client_num ? GOLD : WHITE, vn);
        y += 22;
    }
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}

void hud_scoreboard(GSGLOBAL *gs, const Session *s, const char *gametype)
{
    const int cx = (int)gs->Width / 2, x0 = cx - 250, x1 = cx + 250;
    const uint32_t rows = s->n_scores < 18u ? s->n_scores : 18u;
    const int y0 = 40, top = y0 + 62;
    art_rect(gs, (float)x0, (float)y0, (float)x1, (float)(top + (int)rows * 18 + 8), RGBA(0, 0, 0, 0x70));
    art_rect(gs, (float)x0, (float)(y0 + 38), (float)x1, (float)(y0 + 40), RGBA(0xC0, 0x90, 0x20, 0x80));
    art_shadow_text(gs, ART_BIG, x0 + 12, y0 + 8, WHITE, gametype[0] ? mode_name(gametype) : "Scoreboard");
    if (team_mode(s, gametype)) {
        int x = x1 - 190;
        for (int k = 0; k < 2; k++) {
            const char *icon, *name;
            char t[12];
            side(s, k == 0, &icon, &name);
            art_sprite(gs, icon, (float)x, (float)(y0 + 5), 30.0f, 30.0f, WHITE);
            snprintf(t, sizeof t, "%d", (int)(k == 0 ? s->score_allies : s->score_axis));
            art_shadow_text(gs, ART_BIG, x + 36, y0 + 8, WHITE, t);
            x += 96;
        }
    }
    static const int at[5] = { 292, 340, 394, 448, 492 };    /* the columns' right edges, from the left of the panel */
    static const char *const head[5] = { "Score", "Kills", "Deaths", "Assists", "Ping" };
    art_shadow_text(gs, ART_NORMAL, x0 + 12, y0 + 44, DIM, "Player");
    for (int c = 0; c < 5; c++) right_text(gs, ART_NORMAL, x0 + at[c], y0 + 44, DIM, head[c]);
    for (uint32_t q = 0; q < rows; q++) {
        const int y = top + (int)q * 18;
        const unsigned cn = s->scores[q].client;
        const int own = cn == s->client_num;
        const u64 colour = own ? GOLD : s->scores[q].team == 3 ? DIM : WHITE;
        if (own) art_rect(gs, (float)(x0 + 4), (float)y, (float)(x1 - 4), (float)(y + 18), RGBA(0x60, 0x48, 0, 0x40));
        else if (q & 1u) art_rect(gs, (float)(x0 + 4), (float)y, (float)(x1 - 4), (float)(y + 18), RGBA(0xFF, 0xFF, 0xFF, 0x08));
        if (s->scores[q].team == 1 || s->scores[q].team == 2) {
            const char *icon, *name;
            side(s, s->scores[q].team == 2, &icon, &name);
            art_sprite(gs, icon, (float)(x0 + 8), (float)y, 18.0f, 18.0f, WHITE);
        }
        art_shadow_text(gs, ART_NORMAL, x0 + 30, y + 1, colour, cn < SESSION_CLIENTS && s->names[cn][0] ? s->names[cn] : "?");
        const int v[4] = { (int)s->scores[q].score, (int)s->scores[q].kills, (int)s->scores[q].deaths, (int)s->scores[q].assists };
        char t[12];
        for (int c = 0; c < 4; c++) {
            snprintf(t, sizeof t, "%d", v[c]);
            right_text(gs, ART_NORMAL, x0 + at[c], y + 1, colour, t);
        }
        if (s->scores[q].ping < 0) snprintf(t, sizeof t, "BOT"); else snprintf(t, sizeof t, "%d", (int)s->scores[q].ping);
        right_text(gs, ART_NORMAL, x0 + at[4], y + 1, colour, t);
    }
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}
