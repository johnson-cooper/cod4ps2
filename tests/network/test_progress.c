/* Desktop test of ui/progress (ranks and unlock tables) and the stat bookkeeping of ui/profile. All data is made up.
 * SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <string.h>

#include "ui/profile.h"
#include "ui/progress.h"

static int g_fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); g_fails++; } } while (0)

static int32_t count_of(const void *ctx, int index) { return ((const int32_t *)ctx)[index - 3000]; }

static void test_tables(void)
{
    static char text[] =
        "R|0|0|100|icon_a|A.|First\n"
        "R|1|100|300|icon_b|B.|Second\n"
        "R|2|300|600|icon_c|C.|Third\n"
        "W|20|P|rifle|0|46|pic_rifle|Rifle|Shoots.\n"
        "W|3|S|pistol|2|0|pic_pistol|Pistol|Small.\n"
        "G|102|smoke_grenade|0|Smoke\n"
        "K|160|2|specialty_a|1|Perk A|Does a thing.\n"
        "A|rifle|5|2\n"
        "F|cac|2\n"
        "M|1|Sand\n"
        "M|6|Shiny\n"
        "C|rifle|1|3000|1|5|10|20|1\n"
        "C|carbine|1|3001|0|5|10|20|0\n"
        "W|short|line\n"
        "R|7|0|0|x|y|z\n"        /* out of order: not taken */
        "K|161|2|cut";           /* no end of line: not taken */
    prog_load(text, sizeof text - 1);
    CHECK(prog_loaded() && prog_ranks() == 3);
    CHECK(prog_rank_of(0) == 0 && prog_rank_of(99) == 0 && prog_rank_of(100) == 1 && prog_rank_of(100000) == 2 && prog_rank_of(-5) == 0);
    CHECK(prog_rank(2) && strcmp(prog_rank(2)->name, "Third") == 0 && !prog_rank(3));
    CHECK(prog_items() == 4);
    const ProgItem *w = prog_item('W', 20);
    CHECK(w && w->slot == 'P' && w->attach == 46 && strcmp(w->preview, "pic_rifle") == 0 && strcmp(w->about, "Shoots.") == 0);
    CHECK(prog_item('K', 160) && prog_item('K', 160)->unlock == 1 && !prog_item('K', 161));
    CHECK(prog_item('G', 102) && strcmp(prog_item('G', 102)->name, "Smoke") == 0);
    CHECK(prog_item_by_ref("pistol_mp", 6) == prog_item('W', 3));
    CHECK(prog_attach_rank("rifle", 5) == 2 && prog_attach_rank("rifle", 1) == 0 && prog_attach_rank("pistol", 5) == 0);
    CHECK(prog_feature_rank("cac") == 2 && prog_feature_rank("none") == 0);
    const ProgCamo *c = prog_camo("rifle_mp", 5);
    CHECK(c && c->stat == 3000 && c->gold && !prog_camo("pistol", 6));
    CHECK(strcmp(prog_camo_name(1), "Sand") == 0 && strcmp(prog_camo_name(2), "None") == 0 && strcmp(prog_camo_name(9), "None") == 0);
    int32_t shots[2] = { 0, 0 };
    CHECK(prog_camo_open(c, 0, 0, count_of, shots) && !prog_camo_open(c, 1, 0, count_of, shots) && prog_camo_open(c, 2, 1, count_of, shots));
    CHECK(!prog_camo_open(c, 3, 9, count_of, shots) && !prog_camo_open(NULL, 1, 9, count_of, shots) && prog_camo_open(NULL, 0, 0, count_of, shots));
    shots[0] = 10;
    CHECK(prog_camo_open(c, 3, 0, count_of, shots) && prog_camo_open(c, 5, 0, count_of, shots) && !prog_camo_open(c, 4, 0, count_of, shots));
    shots[0] = 20;
    CHECK(prog_camo_open(c, 4, 0, count_of, shots) && !prog_camo_open(c, 6, 0, count_of, shots));   /* gold: the whole category */
    shots[1] = 20;
    CHECK(prog_camo_open(c, 6, 0, count_of, shots) && !prog_camo_open(prog_camo("carbine", 7), 6, 0, count_of, shots));
}

static void test_stats(void)
{
    Profile p;
    ProfileMatch m;
    profile_defaults(&p);
    memset(&m, 0, sizeof m);
    /* the match's experience total: what was gained is added */
    CHECK(profile_command(&p, &m, "v player_summary_xp \"5\" player_summary_score \"5\""));
    CHECK(profile_get(&p, STAT_XP) == 5);
    CHECK(!profile_command(&p, &m, "v player_summary_xp \"5\""));
    CHECK(profile_command(&p, &m, "v a \"1\" player_summary_xp \"25\""));
    CHECK(profile_get(&p, STAT_XP) == 25);
    CHECK(profile_command(&p, &m, "v player_summary_xp \"10\""));   /* a new match starts over */
    CHECK(profile_get(&p, STAT_XP) == 35);
    CHECK(!profile_command(&p, &m, "v something \"9\"") && !profile_command(&p, &m, "v player_summary_xp") && !profile_command(&p, &m, "d 4 12"));
    /* our own kills and deaths */
    CHECK(profile_kill(&p, &m, 1, 0, 1) && profile_kill(&p, &m, 1, 0, 0));
    CHECK(profile_get(&p, STAT_KILLS) == 2 && profile_get(&p, STAT_HEADSHOTS) == 1 && profile_get(&p, STAT_STREAK) == 2);
    CHECK(profile_kill(&p, &m, 0, 1, 0) && profile_kill(&p, &m, 1, 0, 0));
    CHECK(profile_get(&p, STAT_DEATHS) == 1 && profile_get(&p, STAT_KILLS) == 3 && profile_get(&p, STAT_STREAK) == 2);
    CHECK(!profile_kill(&p, &m, 0, 0, 1));
    /* a ranked server sets the stats itself: from then on nothing is counted here */
    CHECK(profile_command(&p, &m, "N 2301 900"));
    CHECK(profile_get(&p, STAT_XP) == 900 && m.server_stats);
    CHECK(!profile_command(&p, &m, "v player_summary_xp \"80\"") && !profile_kill(&p, &m, 1, 0, 0));
    CHECK(profile_get(&p, STAT_XP) == 900);
    CHECK(!profile_command(&p, &m, "N 99999 1") && !profile_command(&p, &m, "N x") && !profile_command(&p, &m, "N 2301 900"));
    CHECK(profile_stock_class(0, 0) == 25 && profile_stock_class(5, 0) == 0 && profile_stock_class(0, 8) == 0);
    /* the option survives being written and read */
    char out[4096];
    p.unlock_all = 1;
    const size_t n = profile_write(&p, out, sizeof out);
    Profile q;
    profile_defaults(&q);
    profile_parse(&q, out, n);
    CHECK(q.unlock_all == 1 && profile_get(&q, STAT_XP) == 900);
}

int main(void)
{
    test_tables();
    test_stats();
    printf("progress: %s\n", g_fails ? "FAIL" : "PASS");
    return g_fails != 0;
}
