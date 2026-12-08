/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/classmenu.h"

#include <stdio.h>
#include <string.h>

#include "ui/art.h"
#include "ui/menu.h"
#include "ui/progress.h"

#define RGBA(r, g, b, a) GS_SETREG_RGBAQ(r, g, b, a, 0)
#define WHITE RGBA(0x78, 0x78, 0x74, 0x80)
#define DIM RGBA(0x46, 0x48, 0x42, 0x80)
#define GOLD RGBA(0x80, 0x68, 0x20, 0x80)
#define GREEN RGBA(0x58, 0x70, 0x48, 0x80)
#define RED RGBA(0x80, 0x40, 0x30, 0x80)
#define PANEL RGBA(0, 0, 0, 0x48)
#define BAR RGBA(0xB0, 0x88, 0x20, 0x38)    /* behind the row under the cursor */
#define LINE RGBA(0xC0, 0x90, 0x20, 0x70)

static const char *const CLASS_NAME[10] = { "Custom Class 1", "Custom Class 2", "Custom Class 3", "Custom Class 4", "Custom Class 5",
                                            "Assault", "Spec Ops", "Heavy Gunner", "Demolitions", "Sniper" };
static const char *const ROW_NAME[CLASS_ROWS] = { "Primary", "Attachment", "Sidearm", "Attachment", "Perk 1", "Perk 2", "Perk 3", "Special grenade", "Camouflage" };
static const char *const ATTACH_NAME[6] = { "None", "ACOG Scope", "Red Dot Sight", "Silencer", "Grip", "Grenade Launcher" };
static const char *const ATTACH_ABOUT[6] = { "No attachment.", "Magnified optic for medium and long range.", "Clear sight picture for quick aiming.",
    "Quieter shots that stay off the enemy radar.", "Less recoil from a vertical grip.", "Fires grenades from under the barrel. Takes the first perk's place." };

static char kind_of(int row) { return row == ROW_GRENADE ? 'G' : row >= ROW_PERK1 ? 'K' : 'W'; }

static const ProgCamo *camo_of(int weapon)
{
    const ProgItem *w = prog_item('W', (unsigned)weapon);
    return w ? prog_camo(w->ref, strlen(w->ref)) : NULL;
}

unsigned classmenu_need(int row, int v, int weapon)
{
    if (row == ROW_CAMO) {
        const ProgCamo *c = camo_of(weapon);
        return c && (v == 1 || v == 2) ? c->rank : 0u;
    }
    if (row == ROW_PRIMARY_ATT || row == ROW_SECONDARY_ATT) {
        const ProgItem *w = prog_item('W', (unsigned)weapon);
        return w && v > 0 && v < 6 ? prog_attach_rank(w->ref, v) : 0u;
    }
    if (kind_of(row) == 'K' && (v == PERK_NONE || v == PERK_LAUNCHER)) return 0;
    const ProgItem *it = prog_item(kind_of(row), (unsigned)v);
    return it ? it->unlock : 0u;
}

unsigned classmenu_class_need(int c)
{
    if (c < PROFILE_CLASSES) return prog_feature_rank("cac");
    return c == 8 ? prog_feature_rank("demolitions") : c == 9 ? prog_feature_rank("sniper") : 0u;
}

static unsigned rank_now(const Profile *pf) { return prog_rank_of(profile_get(pf, STAT_XP)); }

int classmenu_locked(const Profile *pf, unsigned need) { return !pf->unlock_all && prog_loaded() && need > rank_now(pf); }

static int32_t stat_of(const void *pf, int index) { return profile_get((const Profile *)pf, index); }

int classmenu_value_locked(const Profile *pf, int row, int v, int weapon)
{
    if (row != ROW_CAMO) return classmenu_locked(pf, classmenu_need(row, v, weapon));
    return !pf->unlock_all && !prog_camo_open(camo_of(weapon), v, rank_now(pf), stat_of, pf);
}

/* Value v of a row, as the player reads it. */
static const char *value_name(int row, int v)
{
    if (row == ROW_CAMO) return prog_camo_name(v);
    if (row == ROW_PRIMARY_ATT || row == ROW_SECONDARY_ATT) return v >= 0 && v < 6 ? ATTACH_NAME[v] : "-";
    if (row == ROW_PERK1 && v == PERK_LAUNCHER) return "Grenade Launcher";
    if (v == PERK_NONE) return "None";
    const ProgItem *it = prog_item(kind_of(row), (unsigned)v);
    if (it) return it->name;
    const char *name = menu_item_name(kind_of(row), (unsigned)v);
    return name ? name : "-";
}

/* The icon of a perk: the three explosives have theirs under another name. */
static const char *perk_icon(int v)
{
    if (v == PERK_NONE || v == PERK_LAUNCHER) return "specialty_null";
    const ProgItem *it = prog_item('K', (unsigned)v);
    if (!it) return "specialty_null";
    if (strcmp(it->ref, "c4_mp") == 0) return "specialty_weapon_c4";
    if (strcmp(it->ref, "rpg_mp") == 0) return "specialty_weapon_rpg";
    if (strcmp(it->ref, "claymore_mp") == 0) return "specialty_weapon_claymore";
    return it->ref;
}

static void weapon_picture(GSGLOBAL *gs, int id, float x, float y, float w, float h)
{
    const ProgItem *it = prog_item('W', (unsigned)id);
    if (it) art_preview(gs, it->preview, x, y, w, h);
}

static void right_text(GSGLOBAL *gs, int font, int right, int y, u64 rgba, const char *s)
{
    art_text(gs, font, right - art_text_width(font, s), y, rgba, s);
}

static void centre_text(GSGLOBAL *gs, int font, int centre, int y, u64 rgba, const char *s)
{
    art_text(gs, font, centre - art_text_width(font, s) / 2, y, rgba, s);
}

/* Text broken into lines no wider than `width`; returns the y below it. */
static int wrapped(GSGLOBAL *gs, int x, int y, int width, u64 rgba, const char *s)
{
    char line[96];
    while (*s) {
        size_t fit = 0, n = 0;
        while (s[n] && n + 1 < sizeof line) {
            n++;
            if (s[n] != ' ' && s[n] != 0) continue;
            memcpy(line, s, n);
            line[n] = 0;
            if (art_text_width(ART_NORMAL, line) > width) break;
            fit = n;
        }
        if (!fit) fit = n;
        memcpy(line, s, fit);
        line[fit] = 0;
        art_text(gs, ART_NORMAL, x, y, rgba, line);
        y += 17;
        s += fit;
        while (*s == ' ') s++;
    }
    return y;
}

/* How far into the current rank the experience is, as a bar. */
static void xp_bar(GSGLOBAL *gs, const Profile *pf, int x, int y, int width, int height)
{
    const int32_t xp = profile_get(pf, STAT_XP);
    const ProgRank *r = prog_rank(rank_now(pf));
    float part = 0.0f;
    if (r && r->hi > r->lo && xp > (int32_t)r->lo) part = (float)(xp - (int32_t)r->lo) / (float)(r->hi - r->lo);
    if (part > 1.0f) part = 1.0f;
    art_rect(gs, (float)x, (float)y, (float)(x + width), (float)(y + height), RGBA(0x78, 0x78, 0x70, 0x60));
    art_rect(gs, (float)x, (float)y, (float)x + (float)width * part, (float)(y + height), RGBA(0xD0, 0xA0, 0x28, 0x80));
}

/* Top right of the class screens: the rank at a glance. */
static void badge(GSGLOBAL *gs, const Profile *pf)
{
    const ProgRank *r = prog_rank(rank_now(pf));
    if (!r) return;
    char t[48];
    const int right = (int)gs->Width - 24;
    art_sprite(gs, r->icon, (float)(right - 32), 18.0f, 32.0f, 32.0f, WHITE);
    snprintf(t, sizeof t, "%s  Level %u", r->short_name, rank_now(pf) + 1u);
    right_text(gs, ART_NORMAL, right - 40, 20, WHITE, t);
    xp_bar(gs, pf, right - 160, 40, 120, 5);
}

static void title(GSGLOBAL *gs, const Profile *pf, const char *name)
{
    art_text(gs, ART_BIG, 24, 20, WHITE, name);
    art_rect(gs, 24.0f, 54.0f, (float)(gs->Width - 24), 56.0f, LINE);
    badge(gs, pf);
}

/* The right side of the loadout screens: everything a class carries. */
static void loadout(GSGLOBAL *gs, const int *v)
{
    const int x0 = 196, x1 = (int)gs->Width - 24, cx = (x0 + x1) / 2;
    char t[64];
    art_rect(gs, (float)x0, 62.0f, (float)x1, 398.0f, PANEL);

    art_text(gs, ART_NORMAL, x0 + 8, 66, GREEN, ROW_NAME[ROW_PRIMARY]);
    weapon_picture(gs, v[ROW_PRIMARY], (float)(cx - 96), 72.0f, 192.0f, 96.0f);
    centre_text(gs, ART_BIG, cx, 162, WHITE, value_name(ROW_PRIMARY, v[ROW_PRIMARY]));
    t[0] = 0;
    if (v[ROW_PRIMARY_ATT] > 0) snprintf(t, sizeof t, "%s", value_name(ROW_PRIMARY_ATT, v[ROW_PRIMARY_ATT]));
    if (v[ROW_CAMO] > 0) {
        const size_t at = strlen(t);
        snprintf(t + at, sizeof t - at, "%s%s camo", at ? "  -  " : "", value_name(ROW_CAMO, v[ROW_CAMO]));
    }
    if (t[0]) centre_text(gs, ART_NORMAL, cx, 188, GOLD, t);

    art_rect(gs, (float)(x0 + 8), 208.0f, (float)(x1 - 8), 209.0f, RGBA(0x80, 0x80, 0x78, 0x30));
    art_text(gs, ART_NORMAL, x0 + 8, 212, GREEN, ROW_NAME[ROW_SECONDARY]);
    weapon_picture(gs, v[ROW_SECONDARY], (float)(x0 + 8), 224.0f, 88.0f, 44.0f);
    art_text(gs, ART_NORMAL, x0 + 106, 230, WHITE, value_name(ROW_SECONDARY, v[ROW_SECONDARY]));
    if (v[ROW_SECONDARY_ATT] > 0) art_text(gs, ART_NORMAL, x0 + 106, 248, GOLD, value_name(ROW_SECONDARY_ATT, v[ROW_SECONDARY_ATT]));

    art_rect(gs, (float)(x0 + 8), 272.0f, (float)(x1 - 8), 273.0f, RGBA(0x80, 0x80, 0x78, 0x30));
    for (int k = 0; k < 3; k++) {
        const int row = ROW_PERK1 + k, y = 278 + k * 29;
        art_sprite(gs, perk_icon(v[row]), (float)(x0 + 12), (float)y, 28.0f, 28.0f, WHITE);
        art_text(gs, ART_NORMAL, x0 + 48, y + 6, WHITE, value_name(row, v[row]));
    }
    art_sprite(gs, "w:stun", (float)(x0 + 14), 368.0f, 24.0f, 24.0f, WHITE);
    snprintf(t, sizeof t, "%s", value_name(ROW_GRENADE, v[ROW_GRENADE]));
    art_text(gs, ART_NORMAL, x0 + 48, 372, WHITE, t);
}

/* The values of class c: the player's own, or a default class's. */
static void values_of(const Profile *pf, int c, int *v)
{
    for (int k = 0; k < CLASS_ROWS; k++)
        v[k] = c < PROFILE_CLASSES ? (int)profile_get(pf, CLASS_BASE(c) + CF_PRIMARY + k) : profile_stock_class(c - PROFILE_CLASSES, k);
}

void classmenu_loadouts(GSGLOBAL *gs, const Profile *pf, int count, int cursor)
{
    title(gs, pf, count > PROFILE_CLASSES ? "Choose Class" : "Create a Class");
    int y = 62;
    for (int c = 0; c < count; c++) {
        if (c == 0) { art_text(gs, ART_NORMAL, 24, y, GREEN, "Custom"); y += 18; }
        if (c == PROFILE_CLASSES) { y += 8; art_text(gs, ART_NORMAL, 24, y, GREEN, "Default"); y += 18; }
        const unsigned need = classmenu_class_need(c);
        const int locked = classmenu_locked(pf, need);
        if (c == cursor) {
            art_rect(gs, 20.0f, (float)y, 190.0f, (float)(y + 26), BAR);
            art_rect(gs, 20.0f, (float)y, 23.0f, (float)(y + 26), LINE);
        }
        art_text(gs, ART_NORMAL, 30, y + 4, locked ? DIM : c == cursor ? GOLD : WHITE, CLASS_NAME[c]);
        if (locked) art_sprite(gs, "specialty_locked", 156.0f, (float)(y + 6), 30.0f, 15.0f, WHITE);
        y += 28;
    }
    int v[CLASS_ROWS];
    values_of(pf, cursor, v);
    loadout(gs, v);
    const unsigned need = classmenu_class_need(cursor);
    if (classmenu_locked(pf, need)) {
        char t[64];
        snprintf(t, sizeof t, "%s unlocks at level %u", cursor < PROFILE_CLASSES ? "Create a Class" : CLASS_NAME[cursor], need + 1u);
        centre_text(gs, ART_NORMAL, (196 + (int)gs->Width - 24) / 2, 394, RED, t);
    }
}

/* The right side of the edit and pick screens: one thing, large, with what it does. */
static void detail(GSGLOBAL *gs, const Profile *pf, int row, int v, int weapon)
{
    const int x0 = 236, x1 = (int)gs->Width - 24, cx = (x0 + x1) / 2;
    art_rect(gs, (float)x0, 62.0f, (float)x1, 398.0f, PANEL);
    const char *name = value_name(row, v), *about = "";
    const ProgItem *it = NULL;
    if (row == ROW_CAMO) {
        char skin[16];
        weapon_picture(gs, weapon, (float)(cx - 112), 76.0f, 224.0f, 112.0f);
        snprintf(skin, sizeof skin, "camo:%d", v);
        if (v > 0) art_sprite(gs, skin, (float)(cx - 48), 252.0f, 96.0f, 48.0f, WHITE);
        about = camo_of(weapon) ? "The finish of the primary weapon." : "This weapon takes no camouflage.";
    } else if (row == ROW_PRIMARY_ATT || row == ROW_SECONDARY_ATT) {
        weapon_picture(gs, weapon, (float)(cx - 112), 76.0f, 224.0f, 112.0f);
        if (v >= 0 && v < 6) about = ATTACH_ABOUT[v];
    } else if (row == ROW_PERK1 && v == PERK_LAUNCHER) {
        art_sprite(gs, "specialty_null", (float)(cx - 40), 96.0f, 80.0f, 80.0f, WHITE);
        about = "The grenade launcher takes this perk's place.";
    } else {
        it = v == PERK_NONE ? NULL : prog_item(kind_of(row), (unsigned)v);
        if (kind_of(row) == 'W') weapon_picture(gs, v, (float)(cx - 112), 76.0f, 224.0f, 112.0f);
        else if (kind_of(row) == 'K') art_sprite(gs, perk_icon(v), (float)(cx - 40), 96.0f, 80.0f, 80.0f, WHITE);
        else art_sprite(gs, "w:stun", (float)(cx - 36), 100.0f, 72.0f, 72.0f, WHITE);
        if (it) about = it->about;
    }
    centre_text(gs, art_text_width(ART_BIG, name) > x1 - x0 - 8 ? ART_NORMAL : ART_BIG, cx, 204, WHITE, name);
    int y = wrapped(gs, x0 + 14, 238, x1 - x0 - 28, DIM, about);
    if (classmenu_value_locked(pf, row, v, weapon)) {
        char t[64];
        const ProgCamo *c = row == ROW_CAMO ? camo_of(weapon) : NULL;
        const unsigned heads = prog_camo_headshots(c, v);
        if (heads) snprintf(t, sizeof t, "Headshots with it: %ld of %u", (long)profile_get(pf, c->stat), heads);
        else if (row == ROW_CAMO && v == 6) snprintf(t, sizeof t, "Red Tiger on every weapon of its kind");
        else snprintf(t, sizeof t, "Unlocks at level %u", classmenu_need(row, v, weapon) + 1u);
        if (row == ROW_CAMO) y = 304;
        art_sprite(gs, "specialty_locked", (float)(cx - 30), (float)(y + 12), 60.0f, 30.0f, WHITE);
        centre_text(gs, ART_NORMAL, cx, y + 46, RED, t);
    }
}

void classmenu_edit(GSGLOBAL *gs, const Profile *pf, int editing, int cursor)
{
    title(gs, pf, CLASS_NAME[editing]);
    int v[CLASS_ROWS];
    values_of(pf, editing, v);
    for (int row = 0; row < CLASS_ROWS; row++) {
        const int y = 62 + row * 37;
        art_rect(gs, 20.0f, (float)y, 230.0f, (float)(y + 36), row == cursor ? BAR : PANEL);
        if (row == cursor) art_rect(gs, 20.0f, (float)y, 23.0f, (float)(y + 36), LINE);
        art_text(gs, ART_NORMAL, 30, y + 1, GREEN, ROW_NAME[row]);
        art_text(gs, ART_NORMAL, 30, y + 18, row == cursor ? GOLD : WHITE, value_name(row, v[row]));
        if (row >= ROW_PERK1 && row <= ROW_PERK3) art_sprite(gs, perk_icon(v[row]), 192.0f, (float)(y + 2), 32.0f, 32.0f, WHITE);
        else if (row == ROW_PRIMARY || row == ROW_SECONDARY) weapon_picture(gs, v[row], 150.0f, (float)(y + 1), 68.0f, 34.0f);
        else if (row == ROW_CAMO && v[row] > 0) {
            char skin[16];
            snprintf(skin, sizeof skin, "camo:%d", v[row]);
            art_sprite(gs, skin, 172.0f, (float)(y + 6), 48.0f, 24.0f, WHITE);
        }
    }
    detail(gs, pf, cursor, v[cursor], cursor == ROW_PRIMARY_ATT || cursor == ROW_CAMO ? v[ROW_PRIMARY] : v[ROW_SECONDARY]);
}

void classmenu_pick(GSGLOBAL *gs, const Profile *pf, int editing, int row, const int *option, int n, int cursor, int top)
{
    title(gs, pf, ROW_NAME[row]);
    int v[CLASS_ROWS];
    values_of(pf, editing, v);
    const int weapon = row == ROW_PRIMARY_ATT || row == ROW_CAMO ? v[ROW_PRIMARY] : v[ROW_SECONDARY];
    art_rect(gs, 20.0f, 62.0f, 230.0f, 398.0f, PANEL);
    for (int k = 0; k < PICK_ROWS && top + k < n; k++) {
        const int i = top + k, y = 66 + k * 25;
        const unsigned need = classmenu_need(row, option[i], weapon);
        const int locked = classmenu_value_locked(pf, row, option[i], weapon);
        if (i == cursor) {
            art_rect(gs, 20.0f, (float)y, 230.0f, (float)(y + 24), BAR);
            art_rect(gs, 20.0f, (float)y, 23.0f, (float)(y + 24), LINE);
        }
        if (option[i] == v[row]) art_rect(gs, 27.0f, (float)(y + 9), 33.0f, (float)(y + 15), LINE);   /* what the class holds now */
        art_text(gs, ART_NORMAL, 40, y + 3, locked ? DIM : i == cursor ? GOLD : WHITE, value_name(row, option[i]));
        if (locked) {
            char t[8];
            if (row == ROW_CAMO && option[i] > 2) t[0] = 0;   /* not a level: the panel says what it takes */
            else snprintf(t, sizeof t, "%u", need + 1u);
            right_text(gs, ART_NORMAL, 224, y + 3, RED, t);
            art_sprite(gs, "specialty_locked", (float)(224 - art_text_width(ART_NORMAL, t) - 30), (float)(y + 5), 26.0f, 13.0f, WHITE);
        }
    }
    if (top > 0) right_text(gs, ART_NORMAL, 224, 46 - 8, DIM, "more above");
    if (top + PICK_ROWS < n) right_text(gs, ART_NORMAL, 224, 374, DIM, "more below");
    if (cursor >= 0 && cursor < n) detail(gs, pf, row, option[cursor], weapon);
}

void classmenu_barracks(GSGLOBAL *gs, const Profile *pf)
{
    art_text(gs, ART_BIG, 24, 20, WHITE, "Barracks");
    art_rect(gs, 24.0f, 54.0f, (float)(gs->Width - 24), 56.0f, LINE);
    const int right = (int)gs->Width - 24;
    const unsigned rank = rank_now(pf);
    const ProgRank *r = prog_rank(rank);
    const long xp = (long)profile_get(pf, STAT_XP);
    char t[96];
    art_rect(gs, 24.0f, 62.0f, (float)right, 150.0f, PANEL);
    if (r) {
        art_sprite(gs, r->icon, 36.0f, 70.0f, 64.0f, 64.0f, WHITE);
        art_text(gs, ART_BIG, 112, 70, GOLD, r->name);
        snprintf(t, sizeof t, "Level %u of %u", rank + 1u, prog_ranks());
        art_text(gs, ART_NORMAL, 112, 98, WHITE, t);
        xp_bar(gs, pf, 112, 120, right - 126, 10);
        if (rank + 1u < prog_ranks()) snprintf(t, sizeof t, "%ld / %lu XP", xp, (unsigned long)r->hi);
        else snprintf(t, sizeof t, "%ld XP", xp);
        right_text(gs, ART_NORMAL, right - 14, 98, DIM, t);
    } else art_text(gs, ART_NORMAL, 36, 90, RED, "ui.hud is missing: no ranks");

    static const struct { const char *name; int stat; } rows[] = {
        { "Score", STAT_SCORE }, { "Kills", STAT_KILLS }, { "Deaths", STAT_DEATHS }, { "Assists", STAT_ASSISTS }, { "Headshots", STAT_HEADSHOTS },
        { "Best kill streak", STAT_STREAK }, { "Wins", STAT_WINS }, { "Losses", STAT_LOSSES }, { "Ties", STAT_TIES },
    };
    art_rect(gs, 24.0f, 158.0f, 250.0f, 388.0f, PANEL);
    int y = 164;
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++, y += 22) {
        art_text(gs, ART_NORMAL, 36, y, WHITE, rows[i].name);
        snprintf(t, sizeof t, "%ld", (long)profile_get(pf, rows[i].stat));
        right_text(gs, ART_NORMAL, 238, y, GOLD, t);
    }
    const long k = (long)profile_get(pf, STAT_KILLS), d = (long)profile_get(pf, STAT_DEATHS);
    const long ratio = k * 100 / (d > 0 ? d : 1);
    art_text(gs, ART_NORMAL, 36, y, WHITE, "Kill/death ratio");
    snprintf(t, sizeof t, "%ld.%02ld", ratio / 100, ratio % 100);
    right_text(gs, ART_NORMAL, 238, y, GOLD, t);

    art_rect(gs, 258.0f, 158.0f, (float)right, 388.0f, PANEL);
    art_text(gs, ART_NORMAL, 270, 164, GREEN, "Next unlocks");
    y = 186;
    int shown = 0;
    for (unsigned next = rank + 1u; next < prog_ranks() && shown < 8; next++) {
        for (unsigned i = 0; i < prog_items() && shown < 8; i++) {
            const ProgItem *it = prog_item_at(i);
            if (it->unlock != next) continue;
            art_text(gs, ART_NORMAL, 270, y, WHITE, it->name);
            snprintf(t, sizeof t, "%u", next + 1u);
            right_text(gs, ART_NORMAL, right - 12, y, RED, t);
            y += 22;
            shown++;
        }
    }
    art_text(gs, ART_NORMAL, 24, 391, DIM, pf->unlock_all ? "Everything is unlocked (Options)" : "Experience comes from the servers you play on");
}
