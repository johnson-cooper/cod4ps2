/* Desktop test of the info parsing, the saved server list and the profile text and upload. SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <string.h>

#include "core/controls.h"
#include "network/master_parse.h"
#include "ui/profile.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    static const char info[] = "\xff\xff\xff\xffinfoResponse\n\\hostname\\^1My ^7Server\\mapname\\mp_crash\\gametype\\war\\clients\\7\\sv_maxclients\\24\\protocol\\6\\shortversion\\x21\\pswrd\\1";
    ServerEntry e;
    memset(&e, 0, sizeof e);
    CHECK(master_parse_info((const uint8_t *)info, sizeof info - 1, &e));
    CHECK(strcmp(e.name, "My Server") == 0 && strcmp(e.map, "mp_crash") == 0 && strcmp(e.mode, "war") == 0);
    CHECK(e.players == 7 && e.max_players == 24 && e.protocol == 6 && e.password == 1 && strcmp(e.version, "x21") == 0);
    for (size_t cut = 0; cut < sizeof info; cut++) master_parse_info((const uint8_t *)info, cut, &e);

    static const char open_list[] =
        "# my servers\r\n"
        "10.0.0.2:28961\r\n"
        "  192.0.2.7   # default port\n"
        "300.1.1.1:5\n"
        "1.2.3:4\n"
        "1.2.3.4:0\n"
        "1.2.3.4:70000\n"
        "1.2.3.4:28960 junk\n"
        "\n"
        "5.6.7.8:1234";
    NetAddr4 o[8];
    CHECK(master_parse_addresses(open_list, sizeof open_list - 1, o, 8) == 3);
    CHECK(o[0].ip[0] == 10 && o[0].ip[3] == 2 && o[0].port == 28961);
    CHECK(o[1].ip[0] == 192 && o[1].ip[3] == 7 && o[1].port == 28960);
    CHECK(o[2].ip[3] == 8 && o[2].port == 1234);
    CHECK(master_parse_addresses(open_list, sizeof open_list - 1, o, 1) == 1);
    for (size_t cut = 0; cut < sizeof open_list; cut++) master_parse_addresses(open_list, cut, o, 8);
    CHECK(master_has_address(o, 3, &o[2]) && !master_has_address(o, 2, &o[2]));
    NetAddr4 other = o[0];
    other.port++;
    CHECK(!master_has_address(o, 3, &other));

    /* the saved list: newest first, no duplicates, the oldest drops off, and it reads back as written */
    NetAddr4 saved[3], x[4] = { o[0], o[1], o[2], other };
    unsigned count = 0;
    for (unsigned i = 0; i < 3; i++) count = master_remember(saved, count, 3, &x[i]);
    CHECK(count == 3 && saved[0].port == 1234 && saved[2].port == 28961);
    count = master_remember(saved, count, 3, &saved[2]);
    CHECK(count == 3 && saved[0].port == 28961 && saved[1].port == 1234 && saved[2].port == 28960);
    count = master_remember(saved, count, 3, &x[3]);
    CHECK(count == 3 && saved[0].port == 28962 && saved[1].port == 28961 && saved[2].port == 1234);
    char out[80];
    const size_t len = master_write_addresses(saved, count, out, sizeof out);
    NetAddr4 back[4];
    CHECK(len == strlen(out) && master_parse_addresses(out, len, back, 4) == 3 && back[2].port == 1234 && back[0].ip[0] == 10);
    const size_t cut_len = master_write_addresses(saved, count, out, 20);
    CHECK(cut_len == strlen(out) && master_parse_addresses(out, strlen(out), back, 4) == 1);
    count = master_forget(saved, count, &saved[0]);
    CHECK(count == 2 && saved[0].port == 28961 && saved[1].port == 1234);

    Profile p, q;
    profile_defaults(&p);
    CHECK(profile_get(&p, CLASS_BASE(0) + CF_PRIMARY) == 25 && profile_get(&p, CLASS_BASE(4) + CF_PRIMARY) == 61);
    profile_set(&p, STAT_KILLS, 12);
    p.sensitivity = 8;
    p.class_choice = 2;
    CHECK(strcmp(p.name, "CoD4PS2") == 0);
    profile_set_name(&p, "  A \"b\";^%\\ c  ");
    CHECK(strcmp(p.name, "A b c") == 0);
    profile_set_name(&p, "   ");
    CHECK(strcmp(p.name, "A b c") == 0);
    profile_set_name(&p, "ABCDEFGHIJKLMNOPQRS");
    CHECK(strlen(p.name) == PROFILE_NAME_MAX);
    profile_set_name(&p, "Cap 7");
    CHECK(p.address[0] == 0);
    profile_set_address(&p, "x10.0.0.24: 28961 and much more 1234567");
    CHECK(strcmp(p.address, "10.0.0.24:28961123456") == 0);
    profile_set_address(&p, "10.0.0.24:28961");
    char text[4096];
    const size_t n = profile_write(&p, text, sizeof text);
    profile_defaults(&q);
    profile_parse(&q, text, n);
    CHECK(strcmp(q.address, "10.0.0.24:28961") == 0);
    CHECK(strcmp(q.name, "Cap 7") == 0 &&profile_get(&q, STAT_KILLS) == 12 && q.sensitivity == 8 && q.class_choice == 2 && q.n == p.n);
    CHECK(strcmp(profile_class_response(&q), "custom3") == 0);
    unsigned at = 0, commands = 0;
    char cmd[96];
    while (profile_upload(&p, &at, cmd, sizeof cmd)) {
        CHECK(strlen(cmd) < sizeof cmd && strncmp(cmd, "statsync ", 9) == 0);
        commands++;
        if (commands > 100) break;
    }
    CHECK(at == p.n && commands > 1);

    {   /* the control settings are kept, and an older profile's one sensitivity serves both ways */
        Profile a, b;
        char kept[6144];
        profile_defaults(&a);
        CHECK(a.deadzone_move == 18 && a.deadzone_look == 18 && a.sensitivity_v == 5 && a.vibration == 1);
        a.deadzone_move = 4; a.deadzone_look = 30; a.sensitivity_v = 2; a.sensitivity_ads = 9; a.button_layout = 3; a.aim_toggle = 1; a.vibration = 0;
        const size_t len2 = profile_write(&a, kept, sizeof kept);
        profile_defaults(&b);
        profile_parse(&b, kept, len2);
        CHECK(b.deadzone_move == 4 && b.deadzone_look == 30 && b.sensitivity_v == 2 && b.sensitivity_ads == 9 && b.button_layout == 3 && b.aim_toggle == 1 && b.vibration == 0);
        profile_defaults(&b);
        profile_parse(&b, "sensitivity 8\ndeadzone_move 90\n", 31);
        CHECK(b.sensitivity == 8 && b.sensitivity_v == 8 && b.deadzone_move == 18);

        {   /* the frame rate settings: balanced players, automatic detail and every-frame checks unless chosen otherwise */
            Profile c, d;
            char kept2[6144];
            profile_defaults(&c);
            CHECK(c.players_detailed == 0 && c.auto_detail == 1 && c.half_checks == 0 && c.vu1_program == COD4PS2_VU1_DEFAULT);
            c.players_detailed = 1; c.auto_detail = 0; c.half_checks = 1; c.vu1_program = 1;
            const size_t len3 = profile_write(&c, kept2, sizeof kept2);
            profile_defaults(&d);
            profile_parse(&d, kept2, len3);
            CHECK(d.players_detailed == 1 && d.auto_detail == 0 && d.half_checks == 1 && d.vu1_program == 1);
            profile_defaults(&d);
            profile_parse(&d, "auto_detail 7\nvu1_program 9\n", 28);
            CHECK(d.auto_detail == 1 && d.vu1_program == COD4PS2_VU1_DEFAULT);
        }

        float sx, sy;
        controls_stick(0.1f, 0.0f, 18, CURVE_LINEAR, &sx, &sy);
        CHECK(sx == 0.0f && sy == 0.0f);
        controls_stick(1.0f, 0.0f, 18, CURVE_PRECISE, &sx, &sy);
        CHECK(sx > 0.999f && sx < 1.001f);
        controls_stick(0.59f, 0.0f, 18, CURVE_LINEAR, &sx, &sy);
        CHECK(sx > 0.49f && sx < 0.51f);
        controls_stick(0.59f, 0.0f, 18, CURVE_PRECISE, &sx, &sy);
        CHECK(sx > 0.24f && sx < 0.26f);
        controls_stick(0.0f, 0.0f, 0, CURVE_LINEAR, &sx, &sy);
        CHECK(sx == 0.0f && sy == 0.0f);
        for (int layout = 0; layout < LAYOUT_COUNT; layout++)
            for (unsigned bit = 0; bit < 16; bit++)
                CHECK(controls_buttons(layout, controls_buttons(layout, (uint16_t)(1u << bit))) == (uint16_t)(1u << bit));
        CHECK(controls_buttons(LAYOUT_SWAPPED_TRIGGERS, PB_R1 | PB_L2) == (PB_R2 | PB_L1));

        ControlState c;
        PadState pad;
        memset(&c, 0, sizeof c);
        profile_defaults(&a);
        a.aim_toggle = a.sprint_toggle = 1;
#define FRAME(held, went, forward, server) (memset(&pad, 0, sizeof pad), pad.analog = 1, pad.down = (held), pad.pressed = (went), pad.ly = (forward), controls_apply(&c, &a, &pad, 1, 0, (server)))
        FRAME(PB_L2, PB_L2, 0.0f, 0); CHECK(pad.down & PB_L2);
        FRAME(0, 0, 0.0f, 0); CHECK(pad.down & PB_L2);
        FRAME(PB_L2, PB_L2, 0.0f, 0); CHECK(!(pad.down & PB_L2) && !(pad.pressed & PB_L2));
        FRAME(PB_L3, PB_L3, 1.0f, 0); CHECK(pad.down & PB_L3);
        FRAME(0, 0, 1.0f, 1); CHECK(pad.down & PB_L3);
        FRAME(0, 0, 1.0f, 0); CHECK(!(pad.down & PB_L3));   /* the server stopped the run */
        FRAME(PB_L3, PB_L3, 1.0f, 0);
        FRAME(0, 0, 0.0f, 1); CHECK(!(pad.down & PB_L3));   /* the stick was let go */
        FRAME(PB_L3, PB_L3, 1.0f, 0);
        FRAME(PB_R2, PB_R2, 1.0f, 1); CHECK(!(pad.down & PB_L3));   /* firing */
        FRAME(PB_L2, PB_L2, 1.0f, 0);
        controls_apply(&c, &a, &pad, 0, 0, 0);
        CHECK(!c.aiming && !c.sprinting);
#undef FRAME
    }

    printf("master/profile: %s\nRESULT: %s\n", fails ? "FAIL" : "PASS", fails ? "FAIL" : "PASS");
    return fails != 0;
}
