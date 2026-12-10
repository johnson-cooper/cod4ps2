/* Desktop test of the CoD4x match code with made-up field tables, weapon names and menus (no game data), and of the
 * AES block against the FIPS-197 example.
 * SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <string.h>

#include "network/aes128.h"
#include "network/x4game.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint32_t rng = 12345u;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static uint8_t file[X4_FIELDS_BYTES];
static size_t n_file;
static void f16(uint32_t v) { file[n_file++] = (uint8_t)v; file[n_file++] = (uint8_t)(v >> 8); }

/* A field table of the right shape: a few fields of every coding in every structure. */
static void make_fields(void)
{
    static const int codes[] = { 0, -89, -99, -88, -100, -87, -86, -98, -97, -96, -95, 1, 8, 16, -8, 32 };
    n_file = 0;
    memcpy(file, "NF4T", 4);
    n_file = 4;
    f16(1);
    f16(X4_TABLES);
    for (int t = 0; t < X4_TABLES; t++) {
        f16(12);
        for (int i = 0; i < 12; i++) {
            f16(rnd() % 8u);   /* inside the smallest structure */
            file[n_file++] = (uint8_t)codes[rnd() % (sizeof codes / sizeof codes[0])];
            file[n_file++] = (uint8_t)(rnd() % 4u);
        }
    }
    f16(X4F_COUNT);
    for (int i = 0; i < X4F_COUNT; i++) f16(0);
}

static void test_aes(void)
{
    uint8_t key[16], block[16];
    static const uint8_t want[16] = { 0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a };
    for (int i = 0; i < 16; i++) { key[i] = (uint8_t)i; block[i] = (uint8_t)(i * 0x11); }
    Aes128 a;
    aes128_init(&a, key);
    aes128_encrypt(&a, block);
    CHECK(memcmp(block, want, 16) == 0);
}

static void test_bits(void)
{
    uint8_t buf[64];
    X4Out o;
    x4_out_init(&o, buf, sizeof buf);
    x4_put_bits(&o, 5, 3);
    x4_put32(&o, 0xa1b2c3d4u);       /* whole bytes go after the byte the bits are in */
    x4_put_bits(&o, 0x2d, 7);        /* the bits carry on in that byte, then in a new one */
    x4_put8(&o, 0x7e);
    CHECK(!o.bad);
    X4Msg m;
    x4_msg_init(&m, NULL, buf, o.n);
    CHECK(x4_bits(&m, 3) == 5);
    CHECK(x4_read32(&m) == 0xa1b2c3d4u);
    CHECK(x4_bits(&m, 7) == 0x2d);
    CHECK(x4_read8(&m) == 0x7e && !m.bad);
    (void)x4_read8(&m);
    CHECK(m.bad);
    x4_out_init(&o, buf, 2);
    x4_put32(&o, 1);
    CHECK(o.bad && o.n == 2);
}

static void test_fields(X4Fields *f)
{
    make_fields();
    CHECK(x4_fields_load(f, file, n_file) == 1);
    for (size_t cut = 0; cut < n_file; cut++) CHECK(x4_fields_load(f, file, cut) == 0);
    file[10] = 0xff; file[11] = 0x7f;   /* a position outside the structure */
    CHECK(x4_fields_load(f, file, n_file) == 0);
    make_fields();
    CHECK(x4_fields_load(f, file, n_file) == 1);
    CHECK(f->at[X4F_BOB_CYCLE] == 0 && f->at[X4F_HOLD_BREATH] == 0);
    {   /* a file from before the sway work names two fields fewer: it still loads, the two read as missing */
        const size_t at_count = n_file - 2u - 2u * X4F_COUNT;
        file[at_count] = (uint8_t)X4F_BOB_CYCLE; file[at_count + 1] = (uint8_t)(X4F_BOB_CYCLE >> 8);
        CHECK(x4_fields_load(f, file, at_count + 2u + 2u * X4F_BOB_CYCLE) == 1);
        CHECK(f->at[X4F_BOB_CYCLE] == X4_NO_FIELD && f->at[X4F_HOLD_BREATH] == X4_NO_FIELD);
        CHECK(f->at[X4F_PERKS] == 0);
    }
    make_fields();
}

static Session sess;
static X4Game game;
static uint32_t base[2048];

static void test_game(const X4Fields *f)
{
    static uint8_t clip[256], ammo[256];
    static const char names[] = "second_mp\nfirst_mp\n";
    session_init(&sess, 0);
    x4_game_init(&game, f, &sess, base, 2048);
    x4_game_weapons(&game, names, sizeof names - 1u, clip, ammo);
    for (const char *p = "first_mp second_mp"; ; p++) {
        x4_game_weapon_char(&game, (uint8_t)*p);
        if (!*p) break;
    }
    CHECK(game.to_local[1] == 2 && game.to_local[2] == 1 && game.to_server[1] == 2 && game.to_server[2] == 1);

    char out[SESSION_CMD_MAX];
    x4_game_string(&game, 1970 + 3, "changeclass");
    x4_game_outgoing(&game, "mr 7 changeclass assault_mp", out);
    CHECK(strcmp(out, "mr 7 3 assault_mp") == 0);
    x4_game_outgoing(&game, "mr 7 nosuchmenu x", out);
    CHECK(strcmp(out, "mr 7 nosuchmenu x") == 0);
    x4_game_outgoing(&game, "score", out);
    CHECK(strcmp(out, "score") == 0);

    const uint32_t before = sess.menu_seq;
    x4_game_command(&game, "t 3");
    CHECK(sess.menu_seq == before + 1u && strcmp(sess.open_menu, "changeclass") == 0);
    x4_game_command(&game, "t 31");     /* no menu of that number */
    x4_game_command(&game, "t 99999");
    {   /* the server hands over a weapon; with nothing in hand the client still names one */
        static uint8_t primary[256];
        const uint32_t seq = game.session->weapon_ask_seq;
        x4_game_command(&game, "a 7");
        CHECK(game.session->weapon_ask_seq == seq + 1u && game.session->weapon_asked != 0u);
        x4_game_command(&game, "a 99999");
        CHECK(game.session->weapon_asked == 0u);
        Session held = *game.session;
        memset(held.inv_owned, 0, sizeof held.inv_owned);
        primary[9] = 1;
        CHECK(x4_weapon_fallback(&held, 5, primary) == 0u);
        held.inv_owned[0] = (1u << 5) | (1u << 9);
        CHECK(x4_weapon_fallback(&held, 5, primary) == 5u);
        CHECK(x4_weapon_fallback(&held, 6, primary) == 9u);
    }
    x4_game_command(&game, "t");
    x4_game_command(&game, "");
    CHECK(sess.menu_seq == before + 1u);

    sess.team[4] = 2;                   /* the scoreboard: rows, both team scores, the limit, then seven numbers a row */
    x4_game_command(&game, "b 2 40 55 750 4 125 48 24 1 25 2 0 -5 -1 3 0 1 0");
    CHECK(sess.n_scores == 2 && sess.score_axis == 40 && sess.score_allies == 55);
    CHECK(sess.scores[0].client == 4 && sess.scores[0].score == 125 && sess.scores[0].ping == 48 && sess.scores[0].deaths == 24
          && sess.scores[0].kills == 25 && sess.scores[0].assists == 2 && sess.scores[0].team == 2);
    CHECK(sess.scores[1].client == 0 && sess.scores[1].score == -5 && sess.scores[1].ping == 0);
    x4_game_command(&game, "b 9 1 2 3 1 1");        /* cut short: the rows that are whole */
    CHECK(sess.n_scores == 0);
    x4_game_command(&game, "b 99999 0 0 0 200 1 1 1 1 1 1 3 7 7 7 0 7 7");   /* a row for no slot of ours is left out */
    CHECK(sess.n_scores == 1 && sess.scores[0].client == 3);
    x4_game_command(&game, "b x");

    x4_game_level(&game);
    CHECK(sess.open_menu[0] == 0 && game.menu[3][0] == 0 && sess.snaps_ok == 0);

    CHECK(x4_command_hash("") == 0 && x4_command_hash("a") != x4_command_hash("b"));
    UserCmd c;
    memset(&c, 0, sizeof c);
    c.server_time = 1000;
    c.forwardmove = 127;
    uint8_t buf[256];
    X4Out o;
    x4_out_init(&o, buf, sizeof buf);
    x4_game_move(&o, &game, 0x1234u, 0u, &c);
    CHECK(!o.bad && o.n > 16u);
}

/* A snapshot message with nothing in the player state but what is asked for, and no clients. health < 0: stats not
 * sent. clip < 0: no clip sent. ent: an entity mentioned (removed or at its baseline), or none. */
static uint32_t make_snapshot(uint8_t *buf, uint32_t delta, int health, int clip, int ent, int removed)
{
    X4Out o;
    x4_out_init(&o, buf, 128);
    x4_put32(&o, 1000);
    x4_put8(&o, delta);
    x4_put8(&o, 0);
    x4_put_bits(&o, 1, 1);          /* origin follows */
    x4_put_bits(&o, 0, 4);          /* no player fields */
    x4_put_bits(&o, health >= 0, 1);
    if (health >= 0) { x4_put_bits(&o, 1, 5); x4_put8(&o, (uint32_t)health); x4_put8(&o, (uint32_t)health >> 8); }
    x4_put_bits(&o, 0, 1);          /* ammo */
    for (int j = 0; j < 8; j++) {
        x4_put_bits(&o, !j && clip >= 0, 1);
        if (!j && clip >= 0) { x4_put8(&o, 2); x4_put8(&o, 0); x4_put8(&o, (uint32_t)clip); x4_put8(&o, 0); }
    }
    x4_put_bits(&o, 0, 3);          /* objectives, hud, weapon models */
    if (ent >= 0) {
        x4_put_bits(&o, 0, 1); x4_put_bits(&o, 1, 1); x4_put_bits(&o, (uint32_t)ent, 10);
        x4_put_bits(&o, removed, 1);
        if (!removed) x4_put_bits(&o, 0, 1);
    }
    x4_put_bits(&o, 0, 1); x4_put_bits(&o, 1, 1); x4_put_bits(&o, 1023, 10);   /* end of entities */
    x4_put_bits(&o, 0, 1);          /* end of clients */
    CHECK(!o.bad);
    return o.n;
}

static int take(uint32_t number, uint32_t delta, int health, int clip, int ent, int removed)
{
    uint8_t buf[128];
    X4Msg m;
    x4_msg_init(&m, NULL, buf, make_snapshot(buf, delta, health, clip, ent, removed));
    return x4_game_snapshot(&game, &m, number);
}

/* What a delta leaves out is as it was in the snapshot it is made against. */
static void test_delta(const X4Fields *f)
{
    static uint32_t hist[1024];
    session_init(&sess, 0);
    x4_game_init(&game, f, &sess, base, 2048);
    CHECK(take(10, 0, 100, 30, 5, 0) == 1);
    CHECK(!x4_game_has(&game, 10));                 /* nowhere to keep it */
    CHECK(take(11, 1, -1, -1, -1, 0) == 0 && game.delta_missed == 1);
    x4_game_history(&game, hist, 1024);
    CHECK(take(20, 0, 100, 30, 5, 0) == 1 && x4_game_has(&game, 20));
    CHECK(sess.health == 100 && sess.inv_clip[1] == 30 && sess.ents_total == 1);
    CHECK(take(21, 1, -1, -1, 7, 0) == 1);
    CHECK(sess.health == 100 && sess.inv_clip[1] == 30 && sess.ents_total == 2);
    CHECK(take(23, 2, 60, 29, 5, 1) == 1);          /* against 21: entity 5 gone, 7 stays */
    CHECK(sess.health == 60 && sess.inv_clip[1] == 29 && sess.ents_total == 1);
    CHECK(take(24, 4, -1, -1, -1, 0) == 1);         /* against the older 20 */
    CHECK(sess.health == 100 && sess.inv_clip[1] == 30 && sess.ents_total == 1);
    for (uint32_t n = 25; n < 400; n++) {           /* round the ring many times */
        CHECK(take(n, 1 + (n > 28 ? n % 3u : 0u), (int)n, -1, -1, 0) == 1);
        CHECK(sess.health == (int)n && sess.inv_clip[1] == 30 && sess.ents_total == 1);
    }
    CHECK(!x4_game_has(&game, 20) && x4_game_has(&game, 399));
    x4_game_level(&game);
    CHECK(!x4_game_has(&game, 399));
}

/* A player's new fire events are heard once; what was already there when they came into view is not. */
static void test_shots(const X4Fields *fields)
{
    static X4Fields f;
    f = *fields;
    f.at[X4F_E_TYPE] = 1; f.at[X4F_E_SEQUENCE] = 2; f.at[X4F_E_WEAPON] = 3; f.at[X4F_E_ORIGIN] = 4; f.at[X4F_E_EVENTS] = 8;
    session_init(&sess, 0);
    x4_game_init(&game, &f, &sess, base, 2048);
    uint32_t w[16] = { 0, 1, 5, 7, 0, 0, 0, 0, 26, 26, 26, 26 };
#define SEE() do { memcpy(game.heard_before, game.heard, sizeof game.heard); memset(game.heard, 0, sizeof game.heard); x4_game_shots(&game, 40, w); } while (0)
    SEE();
    CHECK(sess.shot_seq == 0);
    SEE();
    CHECK(sess.shot_seq == 0);
    w[2] = 6; SEE();
    CHECK(sess.shot_seq == 1 && sess.shots[0].weapon == 7 && sess.shots[0].client == 40);
    w[8 + 2] = 3; w[2] = 7; SEE();               /* the new event (slot 6 & 3) is not a shot */
    CHECK(sess.shot_seq == 1);
    w[8 + 3] = 27; w[2] = 8; SEE();
    CHECK(sess.shot_seq == 2);
    w[2] = 2; SEE();                             /* the count went back */
    CHECK(sess.shot_seq == 2);
    memset(game.heard, 0, sizeof game.heard); w[2] = 9; SEE();   /* out of view meanwhile */
    CHECK(sess.shot_seq == 2);
    sess.client_num = 40; w[2] = 10; SEE();      /* our own are heard another way */
    CHECK(sess.shot_seq == 2);
#undef SEE
}

/* An explosion is taken while it is new, once however long its entity stays; a shellshock once. */
static void test_blasts(const X4Fields *fields)
{
    static X4Fields f;
    f = *fields;
    f.at[X4F_E_TYPE] = 1; f.at[X4F_E_SEQUENCE] = 2; f.at[X4F_E_WEAPON] = 3; f.at[X4F_E_ORIGIN] = 4; f.at[X4F_E_EVENTS] = 8; f.at[X4F_E_CLIENT] = 12;
    session_init(&sess, 0);
    x4_game_init(&game, &f, &sess, base, 2048);
    uint32_t w[16] = { 0, 0, 1, 37, 0, 0, 0, 0, 45, 0, 0, 0, 3 };
#define SEE(num, t) do { sess.n_blasts = 0; x4_game_blasts_begin(&game); x4_game_blast(&game, num, w, t); } while (0)
    SEE(100, 1000);
    CHECK(sess.n_blasts == 1 && sess.blasts[0].what == 2 && sess.blasts[0].weapon == 37 && sess.blasts[0].num == 100 && sess.blasts[0].client == 3);
    SEE(100, 1200);
    CHECK(sess.n_blasts == 1);
    SEE(100, 9000);                              /* a cloud's entity that stays: not a new explosion */
    CHECK(sess.n_blasts == 0);
    x4_game_blasts_begin(&game);                 /* gone, */
    x4_game_blasts_begin(&game);
    SEE(100, 9100);                              /* and the number used again */
    CHECK(sess.n_blasts == 1);
    w[1] = 4; w[8] = 44; SEE(101, 100);          /* a grenade still flying: its bounce events are not explosions */
    CHECK(sess.n_blasts == 0);
    w[8] = 46; SEE(101, 200);                    /* a rocket that hit keeps its missile entity */
    CHECK(sess.n_blasts == 1 && sess.blasts[0].what == 2);
    w[1] = 0; w[8] = 44; SEE(102, 100);          /* a bounce on a plain entity */
    CHECK(sess.n_blasts == 0);
    w[1] = 17 + 46; w[2] = 0; SEE(103, 100);     /* an entity that is only a rocket's explosion */
    CHECK(sess.n_blasts == 1);
    w[1] = 17 + 66; SEE(104, 100);               /* a kill notice is not */
    CHECK(sess.n_blasts == 0);
#undef SEE
    static uint32_t ps[560];
    x4_game_string(&game, 1954 + 1, "flashbang");
    x4_game_string(&game, 1954 + 15, "concussion_grenade_mp");
    ps[395] = 15; ps[396] = 40200; ps[397] = 5539;
    x4_game_shock(&game, ps);
    x4_game_shock(&game, ps);
    CHECK(sess.shock_seq == 1 && sess.shock_kind == 2 && sess.shock_ms == 5539);
    ps[395] = 1; ps[396] = 41000; x4_game_shock(&game, ps);
    CHECK(sess.shock_seq == 2 && sess.shock_kind == 1);
    ps[395] = 0; ps[396] = ps[397] = 0; x4_game_shock(&game, ps);
    ps[395] = 99; ps[396] = 5; ps[397] = 10; x4_game_shock(&game, ps);   /* no such shock */
    CHECK(sess.shock_seq == 2);
}

/* The knife lunges at the nearest enemy ahead within reach. */
static void test_lunge(void)
{
    float yaw = 0.0f;
    uint8_t dist = 0;
    session_init(&sess, 0);
    sess.client_num = 0;
    sess.n_ents = 1;
    sess.ents[0].etype = 1; sess.ents[0].num = sess.ents[0].client = 1;
    sess.ents[0].origin[1] = 100.0f;             /* due +y: yaw 90 */
    CHECK(session_melee_target(&sess, 80.0f, &yaw, &dist) == 1 && yaw > 89.0f && yaw < 91.0f && dist == 100);
    CHECK(session_melee_target(&sess, -265.0f, &yaw, &dist) == 1);
    CHECK(session_melee_target(&sess, 0.0f, &yaw, &dist) == 0);     /* not looking at them */
    sess.team[0] = sess.team[1] = 1;
    CHECK(session_melee_target(&sess, 90.0f, &yaw, &dist) == 0);    /* a team mate */
    sess.team[1] = 2;
    CHECK(session_melee_target(&sess, 90.0f, &yaw, &dist) == 1);
    sess.ents[0].origin[1] = 400.0f;
    CHECK(session_melee_target(&sess, 90.0f, &yaw, &dist) == 0);    /* too far */
    sess.ents[0].origin[1] = 30.0f;
    CHECK(session_melee_target(&sess, 90.0f, &yaw, &dist) == 0);    /* close enough without */
    sess.ents[0].origin[1] = 100.0f; sess.ents[0].etype = 2;
    CHECK(session_melee_target(&sess, 90.0f, &yaw, &dist) == 0);    /* a body */
}

/* Cut and random messages: refused or taken, never out of bounds (build with /fsanitize=address to have that checked). */
static void test_garbage(X4Fields *f)
{
    static uint8_t data[600];
    for (int round = 0; round < 4000; round++) {
        if (round % 200 == 0) {
            make_fields();
            CHECK(x4_fields_load(f, file, n_file) == 1);
            session_init(&sess, 0);
            x4_game_init(&game, f, &sess, base, round % 400 ? 2048 : 8);
            static uint32_t hist[3000];
            x4_game_history(&game, hist, round % 600 ? 3000 : 100);
        }
        const uint32_t n = rnd() % sizeof data;
        const uint32_t bias = rnd() % 3u;   /* mostly zeros makes the decoder get further */
        for (uint32_t i = 0; i < n; i++) data[i] = (uint8_t)(bias == 0 ? rnd() : bias == 1 ? rnd() & rnd() & rnd() : (rnd() % 8u ? 0 : rnd()));
        if (n > 5u && rnd() % 2u) data[4] = (uint8_t)(rnd() % 4u);   /* a delta that may find its base */
        X4Msg m;
        x4_msg_init(&m, NULL, data, n);
        (void)x4_game_snapshot(&game, &m, (uint32_t)round);
        (void)x4_game_baselines(&game, data, n);
        CHECK(game.base_len <= game.base_cap);
        CHECK(sess.n_ents <= sizeof sess.ents / sizeof sess.ents[0]);
    }
}

int main(void)
{
    static X4Fields f;
    test_aes();
    test_bits();
    test_fields(&f);
    test_game(&f);
    test_delta(&f);
    test_shots(&f);
    test_blasts(&f);
    test_lunge();
    test_garbage(&f);
    printf("x4game: %s\nRESULT: %s\n", fails ? "FAIL" : "PASS", fails ? "FAIL" : "PASS");
    return fails != 0;
}
