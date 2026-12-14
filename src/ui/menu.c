/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/menu.h"

#include <stdio.h>
#include <string.h>

#include <gsInline.h>

#include "core/controls.h"
#include "debug/overlay.h"
#include "platform/net_udp.h"
#include "network/master.h"
#include "platform/gfx.h"
#include "renderer/fx.h"
#include "ui/classmenu.h"
#include "ui/progress.h"

enum { S_CLOSED = 0, S_MAIN, S_PAUSE, S_SERVERS, S_CHOOSE, S_TEAM, S_CLASSES, S_EDIT, S_PICK, S_BARRACKS, S_CONTROLS, S_OPTIONS, S_NAME, S_ADDRESS, S_JOIN, S_BUTTONS, S_PERF, S_COUNT };

#define MAX_ITEMS 64
#define ROWS 14           /* server rows on screen */

typedef struct { uint16_t id; char kind, slot; uint8_t attach; char name[32]; } Item;   /* kind 'W', 'G' or 'K'; slot 'P', 'S', '1'..'3' */

static Item g_item[MAX_ITEMS];
static unsigned g_items;
static Profile *g_pf;
static char g_local[32];
static int g_screen, g_root, g_dirty, g_editing;
static int g_cursor[S_COUNT];
static int g_top, g_net_ready;
static int g_rest_move, g_rest_look;   /* how far the sticks are from centre now, for setting the dead zones */
static int g_forget = -1; /* the browser row TRIANGLE was pressed on once */
static char g_note[64];
static char g_join[MENU_JOIN_LINES][48];

/* ---- the items of Create a Class ---- */

void menu_init(Profile *profile, const char *classes, size_t len, const char *local)
{
    g_pf = profile;
    snprintf(g_local, sizeof g_local, "%.31s", local ? local : "");
    for (char *c = g_local; *c; c++) if (*c == '\r' || *c == '\n') { *c = 0; break; }
    g_items = 0;
    size_t i = 0;
    while (classes && i < len && g_items < MAX_ITEMS) {
        char line[72];
        size_t n = 0;
        while (i < len && classes[i] != '\n') { if (n + 1 < sizeof line && classes[i] != '\r') line[n++] = classes[i]; i++; }
        i++;
        line[n] = 0;
        Item *it = &g_item[g_items];
        memset(it, 0, sizeof *it);
        unsigned id = 0, mask = 0;
        char slot[4] = "", name[32] = "";
        if (line[0] == 'W' && sscanf(line + 1, "%u %3s %31s %u", &id, slot, name, &mask) == 4) it->slot = slot[0];
        else if (line[0] == 'G' && sscanf(line + 1, "%u %31s", &id, name) == 2) it->slot = 'G';
        else if (line[0] == 'K' && sscanf(line + 1, "%u %3s %31s", &id, slot, name) == 3) it->slot = slot[0];
        else continue;
        it->kind = line[0];
        it->id = (uint16_t)id;
        it->attach = (uint8_t)mask;
        snprintf(it->name, sizeof it->name, "%.31s", name);
        g_items++;
    }
}

static const Item *find_item(char kind, unsigned id)
{
    for (unsigned i = 0; i < g_items; i++)
        if (g_item[i].kind == kind && g_item[i].id == id) return &g_item[i];
    return NULL;
}

/* The shown name of a stat table reference. */
static const char *pretty(const char *ref)
{
    static const char *const names[][2] = {
        { "specialty_parabolic", "EAVESDROP" }, { "specialty_gpsjammer", "UAV JAMMER" }, { "specialty_holdbreath", "IRON LUNGS" },
        { "specialty_quieter", "DEAD SILENCE" }, { "specialty_longersprint", "EXTREME CONDITIONING" }, { "specialty_detectexplosive", "BOMB SQUAD" },
        { "specialty_explosivedamage", "SONIC BOOM" }, { "specialty_pistoldeath", "LAST STAND" }, { "specialty_grenadepulldeath", "MARTYRDOM" },
        { "specialty_bulletdamage", "STOPPING POWER" }, { "specialty_bulletpenetration", "DEEP IMPACT" }, { "specialty_bulletaccuracy", "STEADY AIM" },
        { "specialty_rof", "DOUBLE TAP" }, { "specialty_fastreload", "SLEIGHT OF HAND" }, { "specialty_extraammo", "BANDOLIER" },
        { "specialty_twoprimaries", "OVERKILL" }, { "specialty_armorvest", "JUGGERNAUT" }, { "specialty_fraggrenade", "3 X FRAG" },
        { "specialty_specialgrenade", "3 X SPECIAL GRENADE" }, { "c4_mp", "C4 X 2" }, { "claymore_mp", "CLAYMORE X 2" }, { "rpg_mp", "RPG-7 X 2" },
        { "flash_grenade", "FLASH" }, { "smoke_grenade", "SMOKE" }, { "concussion_grenade", "STUN" },
    };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(ref, names[i][0]) == 0) return names[i][1];
    return ref;
}

/* ---- editing a class ---- */

static int field(int f) { return (int)profile_get(g_pf, CLASS_BASE(g_editing) + f); }
static void set_field(int f, int v) { profile_set(g_pf, CLASS_BASE(g_editing) + f, v); g_dirty = 1; }

const char *menu_item_name(char kind, unsigned id)
{
    const Item *it = find_item(kind, id);
    return it ? pretty(it->name) : NULL;
}

/* What a row of the class being edited can hold, in the order of classes.tbl. */
static int options(int row, int *out)
{
    int n = 0;
    if (row == ROW_PRIMARY_ATT || row == ROW_SECONDARY_ATT) {
        const Item *w = find_item('W', (unsigned)field(row == ROW_PRIMARY_ATT ? CF_PRIMARY : CF_SECONDARY));
        const unsigned mask = w ? w->attach : 0u;
        out[n++] = 0;
        for (int a = 1; a < 6; a++)
            if (mask & (1u << a)) out[n++] = a;
        return n;
    }
    if (row == ROW_CAMO) {
        const ProgItem *w = prog_item('W', (unsigned)field(CF_PRIMARY));
        const ProgCamo *c = w ? prog_camo(w->ref, strlen(w->ref)) : NULL;
        for (int k = 0; k < (c ? c->gold ? CAMO_COUNT : CAMO_COUNT - 1 : 1); k++) out[n++] = k;
        return n;
    }
    if (row == ROW_PERK1 && field(CF_PRIMARY_ATT) == 5) { out[n++] = PERK_LAUNCHER; return n; }   /* the grenade launcher takes the first perk's place */
    const char kind = row == ROW_GRENADE ? 'G' : row >= ROW_PERK1 ? 'K' : 'W';
    const char slot = row == ROW_PRIMARY ? 'P' : row == ROW_SECONDARY ? 'S' : row == ROW_GRENADE ? 'G' : (char)('1' + row - ROW_PERK1);
    for (unsigned i = 0; i < g_items && n < MAX_ITEMS; i++)
        if (g_item[i].kind == kind && g_item[i].slot == slot) out[n++] = g_item[i].id;
    return n;
}

static int locked_value(int row, int v)
{
    const int weapon = field(row == ROW_PRIMARY_ATT || row == ROW_CAMO ? CF_PRIMARY : CF_SECONDARY);
    return classmenu_value_locked(g_pf, row, v, weapon);
}

/* Puts v into a row, with what follows from it. */
static void choose_value(int row, int v)
{
    set_field(CF_SET, 1);
    if (field(CF_PRIMARY + row) == v) return;
    set_field(CF_PRIMARY + row, v);
    if (row == ROW_PRIMARY) { set_field(CF_PRIMARY_ATT, 0); set_field(CF_CAMO, 0); }
    if (row == ROW_SECONDARY) set_field(CF_SECONDARY_ATT, 0);
    if (field(CF_PRIMARY_ATT) == 5) set_field(CF_PERK1, PERK_LAUNCHER);
    else if (field(CF_PERK1) == PERK_LAUNCHER) {   /* the launcher went: the first perk that is open */
        int o[MAX_ITEMS];
        const int n = options(ROW_PERK1, o);
        for (int i = 0; i < n; i++)
            if (!locked_value(ROW_PERK1, o[i])) { set_field(CF_PERK1, o[i]); break; }
    }
}

/* Left and right on the class itself: the next unlocked choice. */
static void edit_row(int row, int step)
{
    int o[MAX_ITEMS];
    const int n = options(row, o);
    int at = 0;
    for (int i = 0; i < n; i++)
        if (o[i] == field(CF_PRIMARY + row)) at = i;
    for (int k = 1; k <= n; k++) {
        const int i = ((at + step * k) % n + n) % n;
        if (!locked_value(row, o[i])) { choose_value(row, o[i]); return; }
    }
}

/* The list of one row's choices, opened with X. */
static int g_pick_row, g_pick[MAX_ITEMS], g_picks;

static void open_pick(int row)
{
    g_pick_row = row;
    g_picks = options(row, g_pick);
    g_cursor[S_PICK] = 0;
    for (int i = 0; i < g_picks; i++)
        if (g_pick[i] == field(CF_PRIMARY + row)) g_cursor[S_PICK] = i;
    g_top = g_cursor[S_PICK] >= PICK_ROWS ? g_cursor[S_PICK] - PICK_ROWS + 1 : 0;
}

/* ---- screens ---- */

static const char *const MAIN_ITEMS[] = { "FIND GAME", "CONNECT TO IP", "CREATE A CLASS", "BARRACKS", "CONTROLS", "OPTIONS" };
static const char *const PAUSE_ITEMS[] = { "RESUME", "CHOOSE CLASS", "CHANGE TEAM", "BARRACKS", "CONTROLS", "OPTIONS", "LEAVE GAME" };
static const char *const TEAM_ITEMS[] = { "AUTO ASSIGN", "MARINES", "OPFOR", "SPECTATE" };
static const char *const TEAM_RESPONSES[] = { "autoassign", "allies", "axis", "spectator" };

static void go(int screen)
{
    g_screen = screen;
    g_note[0] = 0;
}

void menu_open_main(void) { g_root = S_MAIN; go(S_MAIN); }
void menu_open_pause(void) { g_root = S_PAUSE; g_cursor[S_PAUSE] = 0; go(S_PAUSE); }
void menu_close(void) { g_screen = S_CLOSED; }
void menu_open_class(void)
{
    g_root = S_PAUSE;   /* O goes to the pause menu: not spawned yet, but able to change team or leave */
    g_cursor[S_PAUSE] = 0;
    g_cursor[S_CHOOSE] = g_pf->class_choice >= 0 && g_pf->class_choice < 10 ? g_pf->class_choice : 5;
    if (classmenu_locked(g_pf, classmenu_class_need(g_cursor[S_CHOOSE]))) g_cursor[S_CHOOSE] = 5;
    go(S_CHOOSE);
}
void menu_open_join(void)
{
    g_root = S_MAIN;
    memset(g_join, 0, sizeof g_join);
    go(S_JOIN);
}
int menu_joining(void) { return g_screen == S_JOIN; }
void menu_join_line(unsigned row, const char *line)
{
    if (row < MENU_JOIN_LINES) snprintf(g_join[row], sizeof g_join[row], "%.47s", line);
}
int menu_active(void) { return g_screen != S_CLOSED; }
int menu_at_root(void) { return g_screen == g_root; }

int menu_take_dirty(void)
{
    const int d = g_dirty;
    g_dirty = 0;
    return d;
}

enum { OPT_VOLUME = 0, OPT_OVERLAY, OPT_FILTER, OPT_PLAYERS, OPT_DETAIL, OPT_CHECKS, OPT_VU1, OPT_MOTION, OPT_UNLOCK, OPT_PERF, OPT_NAME, OPT_COUNT };
enum { PF_CAP = 0, PF_REACT, PF_CUT, PF_FLOOR, PF_BODIES, PF_RESET, PF_COUNT };
/* with the cap switched off only CAP, BODIES and RESET are listed; the cursor counts listed rows */
static int perf_row(int vis)
{
    static const int off_rows[3] = { PF_CAP, PF_BODIES, PF_RESET };
    return g_pf->perf_cap ? vis : (vis >= 0 && vis < 3 ? off_rows[vis] : PF_RESET);
}
enum { CTL_SENS_H = 0, CTL_SENS_V, CTL_SENS_ADS, CTL_INVERT, CTL_CURVE, CTL_DZ_MOVE, CTL_DZ_LOOK, CTL_STICKS, CTL_BUTTONS,
       CTL_AIM, CTL_SPRINT, CTL_VIBRATION, CTL_SHOW, CTL_RESET, CTL_COUNT };
static const char *const CURVE_NAMES[CURVE_COUNT] = { "LINEAR", "SMOOTH", "PRECISE" };
static const char *const LAYOUT_NAMES[LAYOUT_COUNT] = { "DEFAULT", "TACTICAL", "BUMPER JUMPER", "SWAPPED TRIGGERS" };

static int item_count(int screen)
{
    switch (screen) {
    case S_MAIN: return (int)(sizeof MAIN_ITEMS / sizeof MAIN_ITEMS[0]);
    case S_PAUSE: return (int)(sizeof PAUSE_ITEMS / sizeof PAUSE_ITEMS[0]);
    case S_TEAM: return 4;
    case S_CHOOSE: return 10;
    case S_CLASSES: return PROFILE_CLASSES;
    case S_EDIT: return CLASS_ROWS;
    case S_PICK: return g_picks;
    case S_OPTIONS: return OPT_COUNT;
    case S_CONTROLS: return CTL_COUNT;
    case S_PERF: return g_pf->perf_cap ? PF_COUNT : 3;
    case S_SERVERS: return (int)browser_count();
    default: return 0;
    }
}

/* Typing a server address: digits, a dot and the colon before a port. */
static char g_address[PROFILE_ADDRESS_MAX + 1];

static void enter(const char *item)
{
    if (strcmp(item, "FIND GAME") == 0) {
        go(S_SERVERS);
        g_top = 0;
        g_cursor[S_SERVERS] = 0;
        g_forget = -1;
        browser_refresh(g_local, g_net_ready);
    } else if (strcmp(item, "CONNECT TO IP") == 0) {
        snprintf(g_address, sizeof g_address, "%.21s", g_pf->address[0] ? g_pf->address : g_local);
        g_cursor[S_ADDRESS] = 0;
        go(S_ADDRESS);
    } else if (strcmp(item, "CREATE A CLASS") == 0) go(S_CLASSES);
    else if (strcmp(item, "BARRACKS") == 0) go(S_BARRACKS);
    else if (strcmp(item, "CONTROLS") == 0) go(S_CONTROLS);
    else if (strcmp(item, "OPTIONS") == 0) go(S_OPTIONS);
    else if (strcmp(item, "CHOOSE CLASS") == 0) go(S_CHOOSE);
    else if (strcmp(item, "CHANGE TEAM") == 0) go(S_TEAM);
}

/* The on-screen keyboard. The font draws capitals only, so it offers capitals only. */
#define KEY_COLS 10
static const char *const KEYS[] = { "ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ0123", "456789-_[]", ".!#$&*()+=" };
#define KEY_ROWS (int)(sizeof KEYS / sizeof KEYS[0])
static char g_name[PROFILE_NAME_MAX + 1];

static void name_input(unsigned p)
{
    int *cur = &g_cursor[S_NAME];
    int row = *cur / KEY_COLS, col = *cur % KEY_COLS;
    if (p & PB_UP) row = (row + KEY_ROWS - 1) % KEY_ROWS;
    if (p & PB_DOWN) row = (row + 1) % KEY_ROWS;
    if (p & PB_LEFT) col = (col + KEY_COLS - 1) % KEY_COLS;
    if (p & PB_RIGHT) col = (col + 1) % KEY_COLS;
    *cur = row * KEY_COLS + col;
    size_t n = strlen(g_name);
    if ((p & (PB_CROSS | PB_TRIANGLE)) && n < PROFILE_NAME_MAX) { g_name[n] = (p & PB_CROSS) ? KEYS[row][col] : ' '; g_name[n + 1] = 0; }
    else if ((p & PB_SQUARE) && n) g_name[n - 1] = 0;
    if (p & PB_START) { profile_set_name(g_pf, g_name); g_dirty = 1; go(S_OPTIONS); }
    else if (p & PB_CIRCLE) go(S_OPTIONS);
}

#define PAD_COLS 3
static const char *const PAD_KEYS[] = { "123", "456", "789", ".0:" };
#define PAD_ROWS (int)(sizeof PAD_KEYS / sizeof PAD_KEYS[0])

static void address_input(unsigned p, MenuResult *r)
{
    int *cur = &g_cursor[S_ADDRESS];
    int row = *cur / PAD_COLS, col = *cur % PAD_COLS;
    if (p & PB_UP) row = (row + PAD_ROWS - 1) % PAD_ROWS;
    if (p & PB_DOWN) row = (row + 1) % PAD_ROWS;
    if (p & PB_LEFT) col = (col + PAD_COLS - 1) % PAD_COLS;
    if (p & PB_RIGHT) col = (col + 1) % PAD_COLS;
    *cur = row * PAD_COLS + col;
    const size_t n = strlen(g_address);
    if ((p & PB_CROSS) && n < PROFILE_ADDRESS_MAX) { g_address[n] = PAD_KEYS[row][col]; g_address[n + 1] = 0; g_note[0] = 0; }
    else if ((p & PB_SQUARE) && n) { g_address[n - 1] = 0; g_note[0] = 0; }
    if (p & PB_CIRCLE) go(S_MAIN);
    else if (p & PB_START) {
        NetAddr4 a;
        if (master_parse_addresses(g_address, strlen(g_address), &a, 1) != 1) {
            snprintf(g_note, sizeof g_note, "NOT AN ADDRESS: 10.0.0.2 OR 10.0.0.2:28961");
            return;
        }
        profile_set_address(g_pf, g_address);
        g_dirty = 1;
        r->action = MENU_CONNECT;
        r->to = a;
        menu_open_join();
    }
}

static int bounded(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int cycled(int v, int step, int n) { return (v + step + n) % n; }

static void option_step(int row, int step)
{
    if (row == OPT_VOLUME) g_pf->volume = bounded(g_pf->volume + step, 0, 10);
    else if (row == OPT_OVERLAY) g_pf->overlay = cycled(g_pf->overlay, step ? step : 1, 4);
    else if (row == OPT_FILTER) g_pf->bilinear = !g_pf->bilinear;
    else if (row == OPT_PLAYERS) g_pf->players_detailed = !g_pf->players_detailed;
    else if (row == OPT_DETAIL) g_pf->auto_detail = !g_pf->auto_detail;
    else if (row == OPT_CHECKS) g_pf->half_checks = !g_pf->half_checks;
    else if (row == OPT_VU1) g_pf->vu1_program = cycled(g_pf->vu1_program, step ? step : 1, 4);
    else if (row == OPT_MOTION) g_pf->view_motion = !g_pf->view_motion;
    else if (row == OPT_UNLOCK) g_pf->unlock_all = !g_pf->unlock_all;
    else return;
    g_dirty = 1;
}

static void perf_step(int row, int step)
{
    Profile *p = g_pf;
    switch (row) {
    case PF_CAP: p->perf_cap = !p->perf_cap; break;
    case PF_REACT: p->perf_react = bounded(p->perf_react + step, 0, 10); break;
    case PF_CUT: p->perf_cut = bounded(p->perf_cut + step, 1, 10); break;
    case PF_FLOOR: p->perf_floor = bounded(p->perf_floor + step, 0, 9); break;
    case PF_BODIES: p->perf_bodies = cycled(p->perf_bodies, step ? step : 1, 4); break;
    default: return;
    }
    g_dirty = 1;
}

static void control_step(int row, int step)
{
    Profile *p = g_pf;
    switch (row) {
    case CTL_SENS_H: p->sensitivity = bounded(p->sensitivity + step, 1, 10); break;
    case CTL_SENS_V: p->sensitivity_v = bounded(p->sensitivity_v + step, 1, 10); break;
    case CTL_SENS_ADS: p->sensitivity_ads = bounded(p->sensitivity_ads + step, 1, 10); break;
    case CTL_INVERT: p->invert = !p->invert; break;
    case CTL_CURVE: p->look_curve = cycled(p->look_curve, step, CURVE_COUNT); break;
    case CTL_DZ_MOVE: p->deadzone_move = bounded(p->deadzone_move + 2 * step, 0, 40); break;
    case CTL_DZ_LOOK: p->deadzone_look = bounded(p->deadzone_look + 2 * step, 0, 40); break;
    case CTL_STICKS: p->southpaw = !p->southpaw; break;
    case CTL_BUTTONS: p->button_layout = cycled(p->button_layout, step, LAYOUT_COUNT); break;
    case CTL_AIM: p->aim_toggle = !p->aim_toggle; break;
    case CTL_SPRINT: p->sprint_toggle = !p->sprint_toggle; break;
    case CTL_VIBRATION: p->vibration = !p->vibration; break;
    default: return;
    }
    g_dirty = 1;
}

MenuResult menu_input(const PadState *pad, int net_ready)
{
    MenuResult r = { MENU_NOTHING, { { 0 }, 0 }, NULL };
    if (!menu_active()) return r;
    g_net_ready = net_ready;
    const unsigned p = pad->pressed;
    const int s = g_screen;
    g_rest_move = controls_deflection(pad->lx, pad->ly);
    g_rest_look = controls_deflection(pad->rx, pad->ry);
    if (g_pf->southpaw) { const int v = g_rest_move; g_rest_move = g_rest_look; g_rest_look = v; }
    if (s == S_NAME) { name_input(p); return r; }
    if (s == S_ADDRESS) { address_input(p, &r); return r; }
    if (s == S_JOIN) {
        if (p & PB_CIRCLE) { r.action = MENU_LEAVE; menu_open_main(); }
        return r;
    }
    int n = item_count(s);
    int *cur = &g_cursor[s];
    if (n > 0) {
        if (p & PB_UP) *cur = (*cur + n - 1) % n;
        if (p & PB_DOWN) *cur = (*cur + 1) % n;
        if (*cur >= n) *cur = n - 1;
    }
    const int step = (p & PB_RIGHT) ? 1 : (p & PB_LEFT) ? -1 : 0;
    if (s == S_EDIT && step && g_items) edit_row(*cur, step);
    if (s == S_PICK) {
        if (*cur < g_top) g_top = *cur;
        if (*cur >= g_top + PICK_ROWS) g_top = *cur - PICK_ROWS + 1;
    }
    if (p & (PB_UP | PB_DOWN)) g_note[0] = 0;
    if (s == S_OPTIONS && step) option_step(*cur, step);
    if (s == S_CONTROLS && step) control_step(*cur, step);
    if (s == S_PERF && step) perf_step(perf_row(*cur), step);
    if (s == S_SERVERS) {
        if (p & (PB_UP | PB_DOWN | PB_LEFT | PB_RIGHT | PB_SQUARE)) g_forget = -1;
        if (p & PB_SQUARE) {
            browser_refresh(g_local, net_ready);
            if (!net_ready) snprintf(g_note, sizeof g_note, "THE NETWORK IS NOT UP YET");
        }
        if ((p & PB_TRIANGLE) && n > 0) {   /* twice on the same row removes it */
            if (browser_is_local((unsigned)*cur)) snprintf(g_note, sizeof g_note, "THIS ONE COMES FROM SERVER.TXT");
            else if (browser_busy()) snprintf(g_note, sizeof g_note, "WAIT FOR THE REFRESH TO END");
            else if (g_forget != *cur) { g_forget = *cur; snprintf(g_note, sizeof g_note, "TRIANGLE AGAIN TO REMOVE THIS SERVER"); }
            else if (browser_forget((unsigned)*cur)) { g_forget = -1; g_note[0] = 0; n = item_count(s); }
        }
        if (p & (PB_LEFT | PB_RIGHT)) *cur += (p & PB_RIGHT) ? ROWS : -ROWS;
        if (*cur >= n) *cur = n - 1;
        if (*cur < 0) *cur = 0;
        if (*cur < g_top) g_top = *cur;
        if (*cur >= g_top + ROWS) g_top = *cur - ROWS + 1;
    }
    if (p & PB_CROSS) {
        switch (s) {
        case S_MAIN: enter(MAIN_ITEMS[*cur]); break;
        case S_PAUSE:
            if (strcmp(PAUSE_ITEMS[*cur], "RESUME") == 0) menu_close();
            else if (strcmp(PAUSE_ITEMS[*cur], "LEAVE GAME") == 0) { r.action = MENU_LEAVE; menu_open_main(); }
            else enter(PAUSE_ITEMS[*cur]);
            break;
        case S_TEAM: r.action = MENU_TEAM; r.team = TEAM_RESPONSES[*cur]; menu_close(); break;
        case S_CHOOSE:
            if (classmenu_locked(g_pf, classmenu_class_need(*cur))) { snprintf(g_note, sizeof g_note, "STILL LOCKED: PLAY WITH A DEFAULT CLASS"); break; }
            g_pf->class_choice = *cur; g_dirty = 1; r.action = MENU_CLASS; menu_close();
            break;
        case S_CLASSES:
            if (classmenu_locked(g_pf, classmenu_class_need(*cur))) { snprintf(g_note, sizeof g_note, "STILL LOCKED (OPTIONS HAS UNLOCK ALL)"); break; }
            g_editing = *cur; g_cursor[S_EDIT] = 0; go(S_EDIT);
            break;
        case S_EDIT: if (g_items) { open_pick(*cur); go(S_PICK); } break;
        case S_PICK:
            if (locked_value(g_pick_row, g_pick[*cur])) { snprintf(g_note, sizeof g_note, "NOT UNLOCKED YET"); break; }
            choose_value(g_pick_row, g_pick[*cur]);
            go(S_EDIT);
            break;
        case S_OPTIONS:
            if (*cur == OPT_PERF) { g_cursor[S_PERF] = 0; go(S_PERF); }
            else if (*cur == OPT_NAME) { snprintf(g_name, sizeof g_name, "%s", g_pf->name); g_cursor[S_NAME] = 0; go(S_NAME); }
            else option_step(*cur, 1);
            break;
        case S_CONTROLS:
            if (*cur == CTL_SHOW) go(S_BUTTONS);
            else if (*cur == CTL_RESET) { profile_default_controls(g_pf); g_dirty = 1; snprintf(g_note, sizeof g_note, "CONTROLS ARE BACK TO DEFAULT"); }
            else control_step(*cur, 1);
            break;
        case S_PERF:
            if (perf_row(*cur) == PF_RESET) {
                g_pf->perf_cap = 1; g_pf->perf_react = 5; g_pf->perf_cut = 5; g_pf->perf_floor = 3; g_pf->perf_bodies = 0;
                g_dirty = 1; snprintf(g_note, sizeof g_note, "PERFORMANCE IS BACK TO DEFAULT");
            } else perf_step(perf_row(*cur), 1);
            break;
        case S_SERVERS:
            if (*cur < n) { r.action = MENU_CONNECT; r.to = browser_entry((unsigned)*cur)->addr; menu_open_join(); }
            break;
        default: break;
        }
    }
    if (p & PB_CIRCLE) {
        if (g_screen == S_PICK) go(S_EDIT);
        else if (g_screen == S_EDIT) go(S_CLASSES);
        else if (g_screen == S_BUTTONS) go(S_CONTROLS);
        else if (g_screen == S_PERF) go(S_OPTIONS);
        else if (g_screen == S_PAUSE) menu_close();
        else if (g_screen != S_MAIN) go(g_root);
    }
    if ((p & PB_START) && g_root == S_PAUSE && s != S_CLOSED) menu_close();
    return r;
}

/* ---- drawing ---- */

#define LINES 32
static OverlayLine g_line[LINES];
static unsigned g_lines;

static void text(int x, int y, int scale, uint32_t rgba, const char *s)
{
    if (g_lines >= LINES) return;
    OverlayLine *l = &g_line[g_lines++];
    l->x = x; l->y = y; l->scale = scale; l->rgba = rgba;
    snprintf(l->text, sizeof l->text, "%.47s", s);
}

#define WHITE GS_SETREG_RGBAQ(0xD8, 0xD8, 0xD0, 0x80, 0)
#define GREY GS_SETREG_RGBAQ(0x80, 0x84, 0x78, 0x80, 0)
#define GOLD GS_SETREG_RGBAQ(0xF0, 0xD0, 0x50, 0x80, 0)
#define GREEN GS_SETREG_RGBAQ(0xA0, 0xC8, 0x80, 0x80, 0)

static void list(const char *const *items, int n, int cursor, int y, int scale)
{
    for (int i = 0; i < n; i++)
        text(40, y + i * (9 * scale + 5), scale, i == cursor ? GOLD : WHITE, items[i]);
}

void menu_draw(GSGLOBAL *gs)
{
    if (!menu_active()) return;
    g_lines = 0;
    const int h = (int)gs->Height, w = (int)gs->Width;
    const int s = g_screen;
    const int cur = g_cursor[s];
    fx_wash(gs, 8, 10, 6, s == S_PAUSE || g_root == S_PAUSE ? 78 : 96);
    static const char *const titles[] = { "", "CALL OF DUTY 4", "PAUSED", "FIND GAME", "CHOOSE CLASS", "CHANGE TEAM", "CREATE A CLASS", "EDIT CLASS", "", "BARRACKS", "CONTROLS", "OPTIONS", "PLAYER NAME", "CONNECT TO IP", "JOINING SERVER", "BUTTONS", "PERFORMANCE" };
    if (s != S_CHOOSE && s != S_CLASSES && s != S_EDIT && s != S_PICK && s != S_BARRACKS) text(32, 28, 3, WHITE, titles[s]);   /* those draw their own */
    if (s == S_MAIN) text(34, 56, 1, GREEN, "MODERN WARFARE  -  PS2");
    const char *help = "X SELECT   O BACK";
    char line[64];
    switch (s) {
    case S_MAIN: list(MAIN_ITEMS, item_count(s), cur, 110, 2); help = "X SELECT"; break;
    case S_PAUSE: list(PAUSE_ITEMS, item_count(s), cur, 90, 2); help = "X SELECT   O RESUME"; break;
    case S_TEAM: list(TEAM_ITEMS, 4, cur, 100, 2); break;
    case S_CHOOSE: classmenu_loadouts(gs, g_pf, 10, cur); help = "X SPAWN WITH IT   O BACK"; break;
    case S_CLASSES: classmenu_loadouts(gs, g_pf, PROFILE_CLASSES, cur); help = "X EDIT   O BACK"; break;
    case S_EDIT:
        if (!g_items) { text(40, 100, 1, GOLD, "CLASSES.TBL IS MISSING"); break; }
        classmenu_edit(gs, g_pf, g_editing, cur);
        help = "X SHOW ALL   LEFT/RIGHT CHANGE   O BACK";
        break;
    case S_PICK:
        classmenu_pick(gs, g_pf, g_editing, g_pick_row, g_pick, g_picks, cur, g_top);
        help = "X TAKE IT   O BACK";
        break;
    case S_BARRACKS:
        classmenu_barracks(gs, g_pf);
        help = "O BACK";
        break;
    case S_CONTROLS: {
        const Profile *p = g_pf;
        char rows[CTL_COUNT][48];
        snprintf(rows[CTL_SENS_H], sizeof rows[0], "SENSITIVITY LEFT/RIGHT   %d", p->sensitivity);
        snprintf(rows[CTL_SENS_V], sizeof rows[0], "SENSITIVITY UP/DOWN      %d", p->sensitivity_v);
        snprintf(rows[CTL_SENS_ADS], sizeof rows[0], "SENSITIVITY AIMING       %d", p->sensitivity_ads);
        snprintf(rows[CTL_INVERT], sizeof rows[0], "INVERT LOOK              %s", p->invert ? "ON" : "OFF");
        snprintf(rows[CTL_CURVE], sizeof rows[0], "LOOK RESPONSE            %s", CURVE_NAMES[p->look_curve]);
        snprintf(rows[CTL_DZ_MOVE], sizeof rows[0], "MOVE STICK DEADZONE      %d%%", p->deadzone_move);
        snprintf(rows[CTL_DZ_LOOK], sizeof rows[0], "LOOK STICK DEADZONE      %d%%", p->deadzone_look);
        snprintf(rows[CTL_STICKS], sizeof rows[0], "STICKS                   %s", p->southpaw ? "SOUTHPAW" : "DEFAULT");
        snprintf(rows[CTL_BUTTONS], sizeof rows[0], "BUTTON LAYOUT            %s", LAYOUT_NAMES[p->button_layout]);
        snprintf(rows[CTL_AIM], sizeof rows[0], "AIM DOWN SIGHTS          %s", p->aim_toggle ? "TOGGLE" : "HOLD");
        snprintf(rows[CTL_SPRINT], sizeof rows[0], "SPRINT                   %s", p->sprint_toggle ? "TOGGLE" : "HOLD");
        snprintf(rows[CTL_VIBRATION], sizeof rows[0], "VIBRATION                %s", p->vibration ? "ON" : "OFF");
        snprintf(rows[CTL_SHOW], sizeof rows[0], "SHOW BUTTONS");
        snprintf(rows[CTL_RESET], sizeof rows[0], "RESET TO DEFAULTS");
        for (int i = 0; i < CTL_COUNT; i++) text(40, 66 + i * 19, 1, i == cur ? GOLD : WHITE, rows[i]);
        snprintf(line, sizeof line, "STICKS NOW: MOVE %d%%  LOOK %d%%", g_rest_move, g_rest_look);
        text(40, 66 + CTL_COUNT * 19 + 8, 1, GREEN, line);
        text(40, 66 + CTL_COUNT * 19 + 24, 1, GREY, "LET GO: SET A DEADZONE ABOVE ITS NUMBER");
        help = cur == CTL_SHOW || cur == CTL_RESET ? "X SELECT   O BACK" : "LEFT/RIGHT CHANGE   O BACK";
        break;
    }
    case S_BUTTONS: {
        static const struct { uint16_t bit; const char *button; } keys[] = {
            { PB_R2, "R2" }, { PB_L2, "L2" }, { PB_R1, "R1" }, { PB_L1, "L1" }, { PB_CROSS, "CROSS" }, { PB_CIRCLE, "CIRCLE" },
            { PB_SQUARE, "SQUARE" }, { PB_TRIANGLE, "TRIANGLE" }, { PB_L3, "L3" }, { PB_R3, "R3" },
        };
        static const struct { uint16_t bit; const char *does; } actions[] = {
            { PB_R2, "FIRE" }, { PB_L2, "AIM DOWN SIGHTS" }, { PB_R1, "FRAG GRENADE" }, { PB_L1, "SPECIAL GRENADE" },
            { PB_CROSS, "JUMP / STAND" }, { PB_CIRCLE, "CROUCH, HOLD FOR PRONE" }, { PB_SQUARE, "RELOAD, HOLD TO USE" },
            { PB_TRIANGLE, "SWITCH WEAPON" }, { PB_L3, "SPRINT, HOLD BREATH" }, { PB_R3, "KNIFE" },
        };
        snprintf(line, sizeof line, "LAYOUT: %s", LAYOUT_NAMES[g_pf->button_layout]);
        text(40, 64, 1, GREEN, line);
        snprintf(line, sizeof line, "%-14s%s", "LEFT STICK", g_pf->southpaw ? "LOOK" : "MOVE");
        text(40, 84, 1, WHITE, line);
        snprintf(line, sizeof line, "%-14s%s", "RIGHT STICK", g_pf->southpaw ? "MOVE" : "LOOK");
        text(40, 102, 1, WHITE, line);
        int y = 120;
        for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++, y += 18) {
            const uint16_t acts = controls_buttons(g_pf->button_layout, keys[i].bit);
            for (unsigned k = 0; k < sizeof actions / sizeof actions[0]; k++)
                if (actions[k].bit == acts) snprintf(line, sizeof line, "%-14s%s", keys[i].button, actions[k].does);
            text(40, y, 1, WHITE, line);
        }
        text(40, y, 1, WHITE, "D-PAD         EQUIPMENT AND NIGHT VISION");
        text(40, y + 18, 1, WHITE, "SELECT        SCOREBOARD");
        text(40, y + 36, 1, WHITE, "START         MENU");
        help = "O BACK";
        break;
    }
    case S_OPTIONS: {
        char rows[OPT_COUNT][48];
        snprintf(rows[OPT_VOLUME], sizeof rows[0], "SOUND VOLUME       %d", g_pf->volume);
        {
            static const char *const names[4] = { "OFF", "FULL", "TIMING", "NO PIXELS" };
            snprintf(rows[OPT_OVERLAY], sizeof rows[0], "DEBUG OVERLAY      %s", names[g_pf->overlay & 3]);
        }
        snprintf(rows[OPT_FILTER], sizeof rows[0], "TEXTURE FILTER     %s", g_pf->bilinear ? "BILINEAR" : "TRILINEAR");
        snprintf(rows[OPT_PLAYERS], sizeof rows[0], "PLAYER MODELS     %s", g_pf->players_detailed ? "DETAILED" : "BALANCED");
        snprintf(rows[OPT_DETAIL], sizeof rows[0], "DISTANT DETAIL    %s", g_pf->auto_detail ? "AUTO" : "FULL");
        snprintf(rows[OPT_CHECKS], sizeof rows[0], "HIDDEN CHECKS     %s", g_pf->half_checks ? "HALF" : "FULL");
        {
            static const char *const progs[4] = { "ORIGINAL", "PIPE 1", "PIPE 2", "PIPE 3" };
            snprintf(rows[OPT_VU1], sizeof rows[0], "VU1 PROGRAM      %s", progs[g_pf->vu1_program % 4]);
        }
        snprintf(rows[OPT_MOTION], sizeof rows[0], "RECOIL VIEW KICK  %s", g_pf->view_motion ? "ORIGINAL" : "OFF");
        snprintf(rows[OPT_UNLOCK], sizeof rows[0], "UNLOCK ALL         %s", g_pf->unlock_all ? "ON" : "OFF");
        snprintf(rows[OPT_PERF], sizeof rows[0], "PERFORMANCE        >");
        snprintf(rows[OPT_NAME], sizeof rows[0], "PLAYER NAME        %s", g_pf->name);
        for (int i = 0; i < OPT_COUNT; i++) text(40, 100 + i * 28, i == OPT_NAME ? 1 : 2, i == cur ? GOLD : WHITE, rows[i]);
        help = cur == OPT_NAME ? "X EDIT NAME   O BACK"
             : cur == OPT_PERF ? "X OPEN: FRAME RATE OR DETAIL"
             : cur == OPT_PLAYERS ? "BALANCED: LIGHTER BODIES 3-7 M AWAY"
             : cur == OPT_DETAIL ? "AUTO: FEWER PROPS AND DECALS WHEN SLOW"
             : cur == OPT_CHECKS ? "HALF: HIDDEN PLAYERS EVERY OTHER FRAME"
             : cur == OPT_VU1 ? "HOW THE WORLD IS DRAWN. IF IT GLITCHES, TRY PIPE 2"
             : cur == OPT_MOTION ? "ORIGINAL: THE VIEW KICKS WITH EACH SHOT. OFF: IT STAYS STILL"
             : "LEFT/RIGHT CHANGE   O BACK";
        break;
    }
    case S_PERF: {
        const Profile *p = g_pf;
        static const unsigned floors[10] = { 4, 6, 8, 10, 14, 18, 24, 32, 44, 60 };
        static const char *const bodies[4] = { "HIDE AFTER 1.5 S", "HIDE AFTER 3 S", "HIDE AFTER 6 S", "NEVER HIDE" };
        char bar[24];
        const int sel = perf_row(cur);
        int y = 70, slot = 0;
        text(40, y, 1, GREEN, "A SLOW FRAME DRAWS LESS FAR WORLD.");
        text(40, y + 14, 1, GREEN, "DEFAULTS ARE THE TESTED VALUES.");
        y += 44;
        snprintf(line, sizeof line, "TRIANGLE CAP          %s", p->perf_cap ? "ON" : "OFF");
        text(40, y + 26 * slot++, 1, sel == PF_CAP ? GOLD : WHITE, line);
        if (p->perf_cap) {
            int v = p->perf_react;
            for (int i = 0; i < 10; i++) bar[i] = i < v ? '=' : '-';
            bar[10] = 0;
            snprintf(line, sizeof line, "FRAME RATE PRIORITY   [%s] %d", bar, v);
            text(40, y + 26 * slot++, 1, sel == PF_REACT ? GOLD : WHITE, line);
            v = p->perf_cut;
            for (int i = 0; i < 10; i++) bar[i] = i < v ? '=' : '-';
            bar[10] = 0;
            snprintf(line, sizeof line, "HOW HARD IT CUTS      [%s] %d", bar, v);
            text(40, y + 26 * slot++, 1, sel == PF_CUT ? GOLD : WHITE, line);
            v = p->perf_floor;
            for (int i = 0; i < 10; i++) bar[i] = i <= v ? '=' : '-';
            bar[10] = 0;
            snprintf(line, sizeof line, "LEAST WORLD DETAIL    [%s] %uK", bar, floors[v]);
            text(40, y + 26 * slot++, 1, sel == PF_FLOOR ? GOLD : WHITE, line);
        }
        snprintf(line, sizeof line, "BODIES WITHOUT A GUN   %s", bodies[p->perf_bodies & 3]);
        text(40, y + 26 * slot++, 1, sel == PF_BODIES ? GOLD : WHITE, line);
        text(40, y + 26 * slot, 1, sel == PF_RESET ? GOLD : WHITE, "RESET TO DEFAULTS");
        help = sel == PF_CAP ? "OFF: THE WORLD IS NEVER CUT BY FRAME TIME"
             : sel == PF_REACT ? "HIGHER: STEADIER FPS. LOWER: MORE DETAIL"
             : sel == PF_CUT ? "HIGHER: DROPS MORE DETAIL AT ONCE"
             : sel == PF_FLOOR ? "FEWEST WORLD TRIANGLES. HIGHER: PRETTIER"
             : sel == PF_BODIES ? "A BODY WITH A DROPPED GUN IS KEPT"
             : "X SELECT   O BACK";
        break;
    }
    case S_NAME: {
        snprintf(line, sizeof line, "%s_", g_name);
        text(40, 80, 2, GREEN, line);
        for (int row = 0; row < KEY_ROWS; row++) {
            for (int col = 0; col < KEY_COLS; col++) line[2 * col] = KEYS[row][col], line[2 * col + 1] = ' ';
            line[2 * KEY_COLS - 1] = 0;
            text(40, 130 + row * 28, 2, WHITE, line);
        }
        line[0] = KEYS[cur / KEY_COLS][cur % KEY_COLS];
        line[1] = 0;
        text(40 + (cur % KEY_COLS) * 24, 130 + (cur / KEY_COLS) * 28, 2, GOLD, line);
        text(40 + (cur % KEY_COLS) * 24, 144 + (cur / KEY_COLS) * 28, 2, GOLD, "-");
        text(40, 290, 1, GREY, "A NEW NAME APPLIES THE NEXT TIME YOU JOIN");
        text(40, 308, 1, WHITE, "SQUARE DELETE   TRIANGLE SPACE");
        help = "X TYPE   START SAVE   O CANCEL";
        break;
    }
    case S_ADDRESS: {
        snprintf(line, sizeof line, "%s_", g_address);
        text(40, 80, 2, GREEN, line);
        for (int row = 0; row < PAD_ROWS; row++) {
            snprintf(line, sizeof line, "%c %c %c", PAD_KEYS[row][0], PAD_KEYS[row][1], PAD_KEYS[row][2]);
            text(40, 130 + row * 28, 2, WHITE, line);
        }
        line[0] = PAD_KEYS[cur / PAD_COLS][cur % PAD_COLS];
        line[1] = 0;
        text(40 + (cur % PAD_COLS) * 24, 130 + (cur / PAD_COLS) * 28, 2, GOLD, line);
        text(40 + (cur % PAD_COLS) * 24, 144 + (cur / PAD_COLS) * 28, 2, GOLD, "-");
        text(40, 264, 1, GREY, "THE PORT IS 28960 IF YOU LEAVE IT OUT");
        text(40, 282, 1, WHITE, "SQUARE DELETE");
        help = "X TYPE   START CONNECT   O BACK";
        break;
    }
    case S_JOIN:
        for (int i = 0; i < MENU_JOIN_LINES; i++) text(40, 76 + i * 22, 1, i == 0 ? GREEN : WHITE, g_join[i]);
        help = "O LEAVE";
        break;
    case S_SERVERS: {
        const int count = (int)browser_count();
        snprintf(line, sizeof line, "SAVED SERVERS (%d)", count);
        text(260, 36, 1, GOLD, line);
        text(34, 60, 1, GREEN, g_net_ready ? browser_status() : net_status());
        text(24, 78, 1, GREY, "SERVER               MAP        MODE PLRS  PING");
        for (int k = 0; k < ROWS && g_top + k < count; k++) {
            const unsigned i = (unsigned)(g_top + k);
            const ServerEntry *e = browser_entry(i);
            const char *map = strncmp(e->map, "mp_", 3) == 0 ? e->map + 3 : e->map;
            char who[24];
            if (browser_is_local(i)) snprintf(who, sizeof who, "MY SERVER (SERVER.TXT)");
            else if (e->answered) snprintf(who, sizeof who, "%.22s", e->name);
            else snprintf(who, sizeof who, "%u.%u.%u.%u:%u", e->addr.ip[0], e->addr.ip[1], e->addr.ip[2], e->addr.ip[3], (unsigned)e->addr.port);
            if (!e->answered) snprintf(line, sizeof line, "%-22s %s", who, browser_busy() ? "..." : "(NO ANSWER)");
            else snprintf(line, sizeof line, "%-20.20s %-10.10s %-4.4s %2u/%-2u %3u", who, map, e->mode, e->players, e->max_players, e->ping_ms);
            text(24, 96 + k * 18, 1, g_top + k == cur ? GOLD : browser_is_local(i) ? GREEN : WHITE, line);
        }
        if (!count) text(40, 120, 1, GREY, "NONE YET. JOIN ONE WITH CONNECT TO IP.");
        help = "X JOIN  SQUARE REFRESH  TRIANGLE REMOVE  O BACK";
        break;
    }
    default: break;
    }
    if (g_note[0]) text(24, h - 52, 1, GOLD, g_note);
    text(24, h - 30, 1, GREY, help);
    overlay_table(gs, 0, h - 36, w, h - 18, g_line, g_lines);
}
