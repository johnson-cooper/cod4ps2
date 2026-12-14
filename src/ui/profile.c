/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/profile.h"

#include <stdio.h>
#include <string.h>

int32_t profile_get(const Profile *p, int index)
{
    for (unsigned i = 0; i < p->n; i++)
        if (p->stat[i].index == index) return p->stat[i].value;
    return 0;
}

void profile_set(Profile *p, int index, int32_t value)
{
    if (index < 0 || index >= 4000) return;
    for (unsigned i = 0; i < p->n; i++)
        if (p->stat[i].index == index) { p->stat[i].value = value; return; }
    if (value && p->n < PROFILE_STATS) {
        p->stat[p->n].index = (uint16_t)index;
        p->stat[p->n].value = value;
        p->n++;
    }
}

void profile_set_name(Profile *p, const char *name)
{
    char out[PROFILE_NAME_MAX + 1];
    unsigned n = 0;
    for (; *name && n < PROFILE_NAME_MAX; name++) {
        const char c = *name;
        if (c < 32 || c > 126 || strchr("\"\\;%^", c) || (c == ' ' && n == 0)) continue;
        out[n++] = c;
    }
    while (n && out[n - 1] == ' ') n--;
    if (!n) return;
    out[n] = 0;
    memcpy(p->name, out, n + 1u);
}

void profile_set_address(Profile *p, const char *address)
{
    unsigned n = 0;
    for (; *address && n < PROFILE_ADDRESS_MAX; address++)
        if ((*address >= '0' && *address <= '9') || *address == '.' || *address == ':') p->address[n++] = *address;
    p->address[n] = 0;
}

/* the stock first-run classes: primary, attachment, sidearm, attachment, perk 1, 2, 3, special grenade */
static const int16_t classes[PROFILE_CLASSES][8] = {
    { 25, 5, 0, 0, 191, 160, 154, 103 },
    { 10, 0, 2, 3, 184, 156, 162, 101 },
    { 81, 0, 2, 0, 176, 167, 161, 103 },
    { 71, 0, 0, 0, 186, 156, 154, 102 },
    { 61, 0, 0, 3, 176, 160, 161, 101 },
};

/* A whole number at *s, past spaces and quotes. */
static int number_at(const char **s, int32_t *out)
{
    const char *q = *s;
    while (*q == ' ' || *q == '"') q++;
    const int negative = *q == '-';
    if (negative) q++;
    if (*q < '0' || *q > '9') return 0;
    int32_t v = 0;
    for (; *q >= '0' && *q <= '9'; q++)
        if (v < 100000000) v = v * 10 + (*q - '0');
    *out = negative ? -v : v;
    *s = q;
    return 1;
}

int profile_command(Profile *p, ProfileMatch *m, const char *text)
{
    if (text[0] == 'N' && text[1] == ' ') {
        const char *s = text + 2;
        int32_t index, value;
        if (!number_at(&s, &index) || !number_at(&s, &value) || index < 0 || index >= 4000) return 0;
        if (index == STAT_XP) m->server_stats = 1;
        if (profile_get(p, index) == value) return 0;
        profile_set(p, index, value);
        return 1;
    }
    if (text[0] != 'v' || text[1] != ' ') return 0;
    const char *at = strstr(text, "player_summary_xp");
    if (!at) return 0;
    at += strlen("player_summary_xp");
    if (*at == '"') at++;
    int32_t total;
    if (!number_at(&at, &total) || total < 0) return 0;
    const int32_t gained = total >= m->summary_xp ? total - m->summary_xp : total;   /* less than before: a new match */
    m->summary_xp = total;
    if (m->server_stats || gained <= 0 || gained > 100000) return 0;
    profile_set(p, STAT_XP, profile_get(p, STAT_XP) + gained);
    return 1;
}

static void add_one(Profile *p, int stat) { profile_set(p, stat, profile_get(p, stat) + 1); }

int profile_kill(Profile *p, ProfileMatch *m, int by_me, int of_me, int headshot)
{
    if (m->server_stats || (!by_me && !of_me)) return 0;
    if (of_me) {
        add_one(p, STAT_DEATHS);
        m->streak = 0;
        return 1;
    }
    add_one(p, STAT_KILLS);
    if (headshot) add_one(p, STAT_HEADSHOTS);
    if (++m->streak > profile_get(p, STAT_STREAK)) profile_set(p, STAT_STREAK, m->streak);
    return 1;
}

int profile_stock_class(int c, int k) { return c >= 0 && c < PROFILE_CLASSES && k >= 0 && k < 8 ? classes[c][k] : 0; }

void profile_default_controls(Profile *p)
{
    p->sensitivity = p->sensitivity_v = p->sensitivity_ads = 5;
    p->deadzone_move = p->deadzone_look = 18;
    p->invert = p->look_curve = p->southpaw = p->button_layout = p->aim_toggle = p->sprint_toggle = 0;
    p->vibration = 1;
    p->fix_players = p->fix_setup = p->fix_overlap = p->fix_clip = p->fix_vu1 = p->fix_lists = p->fix_sort = p->fix_strips = 1;
}

void profile_defaults(Profile *p)
{
    memset(p, 0, sizeof *p);
    profile_default_controls(p);
    p->volume = 10;
    p->bilinear = 1;   /* world texture filtering */
    p->auto_detail = 1;
    p->view_motion = 1;
    p->vu1_program = COD4PS2_VU1_DEFAULT;
    p->perf_cap = 1;
    p->perf_react = 5;
    p->perf_cut = 5;
    p->perf_floor = 3;
    p->perf_bodies = 0;
    p->class_choice = 5;
    profile_set_name(p, "CoD4PS2");
    for (int c = 0; c < PROFILE_CLASSES; c++) {
        profile_set(p, CLASS_BASE(c) + CF_SET, 1);
        for (int k = 0; k < 8; k++) profile_set(p, CLASS_BASE(c) + 1 + k, classes[c][k]);
    }
    profile_set(p, 299, 10);   /* the stats version the stock scripts look for */
}

static const struct { const char *name; size_t at; int lo, hi; } OPTIONS[] = {
    { "sensitivity", offsetof(Profile, sensitivity), 1, 10 },
    { "invert", offsetof(Profile, invert), 0, 1 },
    { "volume", offsetof(Profile, volume), 0, 10 },
    { "overlay", offsetof(Profile, overlay), 0, 3 },
    { "class", offsetof(Profile, class_choice), 0, 9 },
    { "unlockall", offsetof(Profile, unlock_all), 0, 1 },
    { "sensitivity_v", offsetof(Profile, sensitivity_v), 1, 10 },
    { "sensitivity_ads", offsetof(Profile, sensitivity_ads), 1, 10 },
    { "deadzone_move", offsetof(Profile, deadzone_move), 0, 40 },
    { "deadzone_look", offsetof(Profile, deadzone_look), 0, 40 },
    { "look_curve", offsetof(Profile, look_curve), 0, 2 },
    { "southpaw", offsetof(Profile, southpaw), 0, 1 },
    { "buttons", offsetof(Profile, button_layout), 0, 3 },
    { "aim_toggle", offsetof(Profile, aim_toggle), 0, 1 },
    { "sprint_toggle", offsetof(Profile, sprint_toggle), 0, 1 },
    { "vibration", offsetof(Profile, vibration), 0, 1 },
    { "bilinear", offsetof(Profile, bilinear), 0, 1 },
    { "detailed_players", offsetof(Profile, players_detailed), 0, 1 },
    { "auto_detail", offsetof(Profile, auto_detail), 0, 1 },
    { "half_checks", offsetof(Profile, half_checks), 0, 1 },
    { "view_motion", offsetof(Profile, view_motion), 0, 1 },
    { "vu1_program", offsetof(Profile, vu1_program), 0, 3 },
    { "perf_cap", offsetof(Profile, perf_cap), 0, 1 },
    { "perf_react", offsetof(Profile, perf_react), 0, 10 },
    { "perf_cut", offsetof(Profile, perf_cut), 1, 10 },
    { "perf_floor", offsetof(Profile, perf_floor), 0, 9 },
    { "perf_bodies", offsetof(Profile, perf_bodies), 0, 3 },
};
#define N_OPTIONS (sizeof OPTIONS / sizeof OPTIONS[0])

static int *option(const Profile *p, unsigned k) { return (int *)((char *)p + OPTIONS[k].at); }

void profile_parse(Profile *p, const char *text, size_t len)
{
    size_t i = 0;
    int has_sensitivity = 0, has_vertical = 0;
    while (i < len) {
        char line[48];
        size_t n = 0;
        while (i < len && text[i] != '\n') { if (n + 1 < sizeof line && text[i] != '\r') line[n++] = text[i]; i++; }
        i++;
        line[n] = 0;
        if (strncmp(line, "name ", 5) == 0) { profile_set_name(p, line + 5); continue; }
        if (strncmp(line, "address ", 8) == 0) { profile_set_address(p, line + 8); continue; }
        char *space = strchr(line, ' ');
        if (!space) continue;
        *space = 0;
        long v = 0;
        int sign = 1;
        const char *d = space + 1;
        if (*d == '-') { sign = -1; d++; }
        while (*d >= '0' && *d <= '9' && v < 100000000L) v = v * 10 + (*d++ - '0');
        v *= sign;
        if (line[0] >= '0' && line[0] <= '9') {
            int index = 0;
            for (const char *c = line; *c >= '0' && *c <= '9' && index < 100000; c++) index = index * 10 + (*c - '0');
            profile_set(p, index, (int32_t)v);
            continue;
        }
        for (unsigned k = 0; k < N_OPTIONS; k++)
            if (strcmp(line, OPTIONS[k].name) == 0 && v >= OPTIONS[k].lo && v <= OPTIONS[k].hi) *option(p, k) = (int)v;
        if (strcmp(line, "sensitivity") == 0) has_sensitivity = 1;
        if (strcmp(line, "sensitivity_v") == 0) has_vertical = 1;
    }
    if (has_sensitivity && !has_vertical) p->sensitivity_v = p->sensitivity;   /* an older profile: one number for both */
}

size_t profile_write(const Profile *p, char *out, size_t cap)
{
    size_t n = 0;
    if (cap > 32) n = (size_t)snprintf(out, cap, "name %s\n", p->name);
    if (p->address[0] && n + 32 < cap) n += (size_t)snprintf(out + n, cap - n, "address %s\n", p->address);
    for (unsigned k = 0; k < N_OPTIONS && n + 32 < cap; k++)
        n += (size_t)snprintf(out + n, cap - n, "%s %d\n", OPTIONS[k].name, *option(p, k));
    for (unsigned i = 0; i < p->n && n + 32 < cap; i++)
        n += (size_t)snprintf(out + n, cap - n, "%u %ld\n", (unsigned)p->stat[i].index, (long)p->stat[i].value);
    return n;
}

int profile_upload(const Profile *p, unsigned *at, char *out, size_t cap)
{
    if (*at >= p->n || cap < 40) return 0;
    size_t n = (size_t)snprintf(out, cap, "statsync");
    while (*at < p->n) {
        char pair[32];
        const int len = snprintf(pair, sizeof pair, " %u %ld", (unsigned)p->stat[*at].index, (long)p->stat[*at].value);
        if (len < 0 || n + (size_t)len >= cap) break;
        memcpy(out + n, pair, (size_t)len + 1);
        n += (size_t)len;
        (*at)++;
    }
    return 1;
}

const char *profile_class_response(const Profile *p)
{
    static const char *const names[10] = { "custom1", "custom2", "custom3", "custom4", "custom5",
                                           "assault_mp", "specops_mp", "heavygunner_mp", "demolitions_mp", "sniper_mp" };
    return names[p->class_choice >= 0 && p->class_choice < 10 ? p->class_choice : 5];
}
