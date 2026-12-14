/* CoD4PS2 - the player's profile: the numbered stats the game keeps (class setups, rank, kills ...), the way they are
 * uploaded to a server, and the PS2 options. Portable (tests/network/test_master.c).
 * The stat numbers and the five stock class setups follow cod4-decomp client/src/profile.rs (GPL-3.0-only).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PROFILE_H
#define COD4PS2_PROFILE_H

#include <stddef.h>
#include <stdint.h>

#define PROFILE_STATS 256            /* nonzero stats kept */
#define PROFILE_CLASSES 5
#define PROFILE_NAME_MAX 15      /* characters in a player name */
#define PROFILE_ADDRESS_MAX 21   /* "255.255.255.255:65535" */
#define CLASS_BASE(i) (200 + 10 * (i))

/* offsets from CLASS_BASE */
enum { CF_SET = 0, CF_PRIMARY, CF_PRIMARY_ATT, CF_SECONDARY, CF_SECONDARY_ATT, CF_PERK1, CF_PERK2, CF_PERK3, CF_GRENADE, CF_CAMO };

enum {  /* mp/playerStatsTable.csv */
    STAT_XP = 2301, STAT_SCORE = 2302, STAT_KILLS = 2303, STAT_STREAK = 2304, STAT_DEATHS = 2305, STAT_ASSISTS = 2307,
    STAT_HEADSHOTS = 2308, STAT_TIME = 2314, STAT_WINS = 2316, STAT_LOSSES = 2317, STAT_TIES = 2318, STAT_HITS = 2322, STAT_SHOTS = 2324,
};

/* The VU1 PROGRAM of a new profile: PIPE 3. -DCOD4PS2_VU1_DEFAULT=2 builds one that starts with PIPE 2, to compare them. */
#ifndef COD4PS2_VU1_DEFAULT
#define COD4PS2_VU1_DEFAULT 3
#endif

typedef struct {
    struct { uint16_t index; int32_t value; } stat[PROFILE_STATS];
    unsigned n;
    /* options */
    int sensitivity;     /* 1..10 left and right, 5 is the stock turn rate */
    int sensitivity_v;   /* 1..10 up and down */
    int sensitivity_ads; /* 1..10 while aiming down sights, 5 changes nothing */
    int deadzone_move, deadzone_look;   /* 0..40 percent of the stick's travel */
    int look_curve;      /* CURVE_ of core/controls.h */
    int southpaw;        /* move with the right stick, look with the left */
    int button_layout;   /* LAYOUT_ of core/controls.h */
    int aim_toggle, sprint_toggle;      /* press once instead of holding */
    int vibration;
    int invert;          /* look up/down reversed */
    int volume;          /* 0..10 */
    int overlay;         /* 0 off, 1 full debug overlay, 2 timing panel, 3 timing panel with the scene's pixels cut off */
    int unlock_all;      /* every class and item, whatever the rank */
    /* the newer speed-ups, each with its own switch so that timings can be compared on the console */
    /* Frame rate changes of 0.0.6, always on: not saved and not in a menu. A test build can set one to 0. */
    int fix_players, fix_setup, fix_overlap, fix_clip, fix_vu1, fix_lists, fix_sort, fix_strips;
    int bilinear;   /* world texture filtering: 0 trilinear, 1 bilinear */
    /* frame rate settings, saved */
    int players_detailed;   /* 0 balanced: a 900-triangle body from 3 m, the full one only closer; 1 the full body out to 7 m */
    int auto_detail;        /* 1 props and decals give up some detail while the frame is slow; 0 they never do */
    int view_motion;        /* 1 the scope sways (L3 holds the breath) and the view bobs as in the original; 0 the view stays still */
    int vu1_program;        /* the world's VU1 program: 0 original strip program, 1 pipelined (revision 1), 2 pipelined (revision 2), 3 one software-pipelined pass (default) */
    /* performance sliders (OPTIONS > PERFORMANCE), saved; the defaults are the tested behaviour */
    int perf_cap;           /* 0/1 the per view triangle cap (default on); off leaves the solid world unlimited by frame time */
    int perf_react;         /* 0..10 how early the world gives up detail: 0 only once a frame misses 33 ms, 5 at 29 ms, 10 at 25 ms */
    int perf_cut;           /* 1..10 how much one update may cut, in tenths (5 = half) */
    int perf_floor;         /* 0..9 index of the fewest solid world triangles it may fall to (10 000 at 3) */
    int perf_bodies;        /* 0..3 bodies with no dropped weapon beside them: hidden after 1.5 s, 3 s, 6 s, or never */
    int half_checks;        /* 1 players hidden behind walls are looked for every other frame (one may show 33 ms late) */
    int class_choice;    /* 0..4 a custom class, 5..9 a stock default class */
    char name[PROFILE_NAME_MAX + 1];
    char address[PROFILE_ADDRESS_MAX + 1];   /* the last address typed in CONNECT TO IP, or "" */
} Profile;

void profile_defaults(Profile *p);
/* Only the control settings back to what a new profile has. */
void profile_default_controls(Profile *p);
/* Takes a player name: characters a server's command line cannot carry are dropped, as are spaces at either end;
 * an empty result leaves the old name. */
void profile_set_name(Profile *p, const char *name);
/* Keeps the digits, dots and colon of a server address. */
void profile_set_address(Profile *p, const char *address);
int32_t profile_get(const Profile *p, int index);
void profile_set(Profile *p, int index, int32_t value);
/* "index value" lines for stats and "name value" lines for options; unknown lines are ignored. */
void profile_parse(Profile *p, const char *text, size_t len);
size_t profile_write(const Profile *p, char *out, size_t cap);
/* The `statsync` command that carries the stats from *at on, no longer than cap - 1. Returns 0 when all are sent. */
int profile_upload(const Profile *p, unsigned *at, char *out, size_t cap);
/* The menu response for the chosen class: "custom1".."custom5" or a stock class name. */
const char *profile_class_response(const Profile *p);
/* Value k (0..7: the fields after CF_SET) of default class c (0..4: assault, spec ops, heavy, demolitions, sniper). */
int profile_stock_class(int c, int k);

/* What this match has told us so far. Zero it at each join. */
typedef struct {
    int32_t summary_xp;     /* the experience the server reports for the match */
    int server_stats;       /* the server sends the stats themselves: nothing is counted here */
    int streak;             /* kills since the last death */
} ProfileMatch;
/* A CoD4x server command that bears on the stats: "N <index> <value>" sets one; "v ... player_summary_xp <total> ..."
 * is the experience earned this match, which an unranked server reports without ever setting the stat. Returns 1 if
 * the profile changed. */
int profile_command(Profile *p, ProfileMatch *m, const char *text);
/* One kill of the feed that we were part of; returns 1 if the profile changed. Not counted when the server sends the
 * stats itself. */
int profile_kill(Profile *p, ProfileMatch *m, int by_me, int of_me, int headshot);

#endif
