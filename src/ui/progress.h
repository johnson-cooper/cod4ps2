/* CoD4PS2 - ranks, items and what each rank unlocks, from the tables in ui.hud (cod4ps2-convert hud). Portable C
 * (tests/network/test_progress.c).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PROGRESS_H
#define COD4PS2_PROGRESS_H

#include <stddef.h>
#include <stdint.h>

#define PROG_RANKS 64
#define PROG_ITEMS 64
#define PROG_ATTACH 24
#define PROG_CAMOS 32     /* weapons that take camouflage */
#define CAMO_COUNT 7      /* none, desert, woodland, digital, red tiger, blue tiger, gold */

typedef struct { uint32_t lo, hi; const char *icon, *short_name, *name; } ProgRank;   /* experience from lo up to hi */

typedef struct {
    char kind;               /* 'W' weapon, 'G' special grenade, 'K' perk */
    char slot;               /* weapons 'P' or 'S', perks '1'..'3', grenades 'G' */
    uint8_t unlock;          /* the rank (from 0) that unlocks it */
    uint8_t attach;          /* weapons: bit n set when attachment n fits */
    uint16_t id;             /* the stats table number a class setup stores */
    const char *ref, *name, *about, *preview;   /* never NULL */
} ProgItem;

/* How a weapon's camouflages open: desert and woodland at a rank, the others after so many headshots with it, gold
 * when every weapon of its category has the red tiger. */
typedef struct {
    const char *ref;
    uint16_t stat;                  /* the profile stat counting its headshots */
    uint16_t digital, blue, red;    /* headshots needed */
    uint8_t tier, rank, gold;       /* category; rank (from 0); whether it has a gold finish */
} ProgCamo;

/* Takes the table text, which is cut up in place and must stay in memory. */
void prog_load(char *text, size_t len);
int prog_loaded(void);
unsigned prog_ranks(void);
/* The rank (from 0) that `xp` experience gives; the level shown to the player is one more. */
unsigned prog_rank_of(int32_t xp);
const ProgRank *prog_rank(unsigned rank);                  /* NULL without tables */
const ProgItem *prog_item(char kind, unsigned id);         /* or NULL */
unsigned prog_items(void);
const ProgItem *prog_item_at(unsigned i);                  /* i below prog_items() */
const ProgItem *prog_item_by_ref(const char *ref, size_t len);
/* The rank that unlocks attachment n (1..5) of a weapon: 0 when the tables do not tie it to a rank. */
unsigned prog_attach_rank(const char *weapon_ref, int n);
/* "demolitions", "sniper" (default classes) or "cac" (Create a Class): the rank that opens it. */
unsigned prog_feature_rank(const char *name);
/* The camouflage entry of a weapon reference ("m16"), or NULL: it takes none. */
const ProgCamo *prog_camo(const char *ref, size_t len);
const char *prog_camo_name(int camo);      /* "None" for 0; never NULL */
/* Whether camouflage 0..6 of a weapon is open at this rank; `stat` reads a profile stat. */
int prog_camo_open(const ProgCamo *c, int camo, unsigned rank, int32_t (*stat)(const void *ctx, int index), const void *ctx);
/* The headshots camouflage 3..5 asks for, or 0. */
unsigned prog_camo_headshots(const ProgCamo *c, int camo);

#endif
