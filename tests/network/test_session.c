/* Desktop test of network/session.c against byte vectors produced by the real cod4-decomp net crate (ClientLink / ServerLink in
 * session.rs, run through its MemNet transport). The first 4 bytes of each datagram are the netchan sequence number. */
#include <stdio.h>
#include <string.h>

#include "network/session.h"

static const unsigned char VEC_SERVER_MSG[] = {
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xe2, 0x01, 0x6d, 0x61,
    0x70, 0x20, 0x6d, 0x70, 0x5f, 0x73, 0x68, 0x69, 0x70, 0x6d, 0x65, 0x6e, 0x74, 0x05, 0x68, 0x65,
    0x6c, 0x6c, 0x6f, 0x00,
};
static const unsigned char VEC_CLIENT_AFTER_2_CMDS[] = {
    0x01, 0x00, 0x00, 0x00, 0x4d, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const unsigned char VEC_CLIENT_FIRST[] = {
    0x01, 0x00, 0x00, 0x00, 0x4d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const unsigned char VEC_SERVER_SNAP[] = {
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x21, 0x00, 0x78, 0x03,
    0x00, 0x00, 0x00, 0x00, 0x20, 0xf1, 0x00, 0x80, 0x66, 0x04, 0xf1, 0x00, 0x00, 0x68, 0x66, 0x86,
    0x7d, 0x68, 0x39, 0xd9, 0xcc, 0xdc, 0xe7, 0x90, 0xc9, 0x60, 0x00, 0x00, 0x60, 0xc0, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x4a, 0xd0, 0x8c, 0x0f, 0x00, 0x00, 0xc9, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};

static const unsigned char VEC_CLIENT_CMDS[] = {
    0x01, 0x00, 0x00, 0x00, 0x4d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x22, 0x01,
    0x73, 0x74, 0x61, 0x74, 0x73, 0x64, 0x6f, 0x6e, 0x65, 0x51, 0x00, 0x6d, 0x72, 0x20, 0x37, 0x20,
    0x74, 0x65, 0x61, 0x6d, 0x5f, 0x6d, 0x61, 0x72, 0x69, 0x6e, 0x65, 0x73, 0x6f, 0x70, 0x66, 0x6f,
    0x72, 0x20, 0x61, 0x75, 0x74, 0x6f, 0x61, 0x73, 0x73, 0x69, 0x67, 0x6e, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x03, 0x66, 0xca, 0x47, 0x33, 0x7d, 0xe0, 0x0e, 0xa7, 0x7f, 0x12, 0x40,
    0x00, 0x00, 0x00, 0x3f, 0x01, 0x00, 0x80, 0xfe, 0xc0, 0xc0, 0x06, 0x00, 0x00, 0x54, 0x1f, 0x68,
    0xc3, 0xc9, 0x40, 0x70, 0x00, 0x84, 0x81, 0x05, 0x00, 0x00, 0xb8, 0x3e, 0x30, 0x86, 0x13, 0x20,
    0x00, 0x00, 0xe0, 0x1f, 0x00,
};

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    Session s;
    uint8_t out[64];
    session_init(&s, 77);
    uint32_t n = session_build(&s, out, sizeof out);
    CHECK(n == sizeof VEC_CLIENT_FIRST - 4);
    CHECK(memcmp(out, VEC_CLIENT_FIRST + 4, n) == 0);

    /* the server message after its 4-byte sequence header */
    CHECK(session_on_message(&s, VEC_SERVER_MSG + 4, sizeof VEC_SERVER_MSG - 4));
    CHECK(s.cmds_taken == 2 && s.rel_received == 2 && s.messages == 1);
    CHECK(strcmp(s.last_cmd, "hello") == 0);
    CHECK(!s.snapshot_seen);
    n = session_build(&s, out, sizeof out);
    CHECK(n == sizeof VEC_CLIENT_AFTER_2_CMDS - 4);
    CHECK(memcmp(out, VEC_CLIENT_AFTER_2_CMDS + 4, n) == 0);

    /* a snapshot: header and player state as ServerLink::send wrote them (server_time 123456, origin 472.4 626 318.9, velocity 0 100 -3.5,
     * viewangles 10.5 -116 0, health 100, command_time 123400; floats are f32 after the wire's canonical rounding) */
    {
        Session t;
        session_init(&t, 77);
        CHECK(session_on_message(&t, VEC_SERVER_SNAP + 4, sizeof VEC_SERVER_SNAP - 4));
        CHECK(t.snapshot_seen && t.snaps_ok == 1 && t.snaps_bad == 0);
        CHECK(t.snap_time == 123456 && t.command_time == 123400 && t.health == 100);
        CHECK(t.origin[0] == 472.4f && t.origin[1] == 626.0f && t.origin[2] == 318.9f);
        CHECK(t.velocity[0] == 0.0f && t.velocity[1] == 100.0f && t.velocity[2] == -3.5f);
        CHECK(t.viewangles[0] == 10.5f && t.viewangles[1] == -116.0f && t.viewangles[2] == 0.0f);
        for (uint32_t len = 0; len < sizeof VEC_SERVER_SNAP - 4; len++) { Session u; session_init(&u, 1); (void)session_on_message(&u, VEC_SERVER_SNAP + 4, len); }
    }
    /* reliable commands and usercmds: the real ClientLink with the same inputs (4 cmds pushed, the newest 3 are sent) */
    {
        Session t;
        session_init(&t, 77);
        CHECK(session_command(&t, "statsdone") && session_command(&t, "mr 7 team_marinesopfor autoassign"));
        for (int i = 0; i < 4; i++) {
            UserCmd c;
            memset(&c, 0, sizeof c);
            c.server_time = 123456 + i * 8;
            c.buttons = i == 2 ? 1 : 0;
            c.angles[0] = 1000 + i; c.angles[1] = 40000 - 5 * i;
            c.forwardmove = 127;
            c.rightmove = (int8_t)(i > 1 ? -127 : 0);
            c.weapon = 4;
            c.gun_pitch = 0.5f * (float)i;
            c.gun_yaw = 1.25f;
            session_push_cmd(&t, &c);
        }
        uint8_t o2[128];
        uint32_t n2 = session_build(&t, o2, sizeof o2);
        CHECK(n2 == sizeof VEC_CLIENT_CMDS - 4);
        CHECK(memcmp(o2, VEC_CLIENT_CMDS + 4, n2 < sizeof VEC_CLIENT_CMDS - 4 ? n2 : sizeof VEC_CLIENT_CMDS - 4) == 0);
        /* the server acknowledges the first command: only the second is repeated */
        uint8_t ackmsg[] = { 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0 };   /* ack 1, then first = 1 and no commands, no snapshot */
        session_on_message(&t, ackmsg, sizeof ackmsg);
        CHECK(t.out_pending == 1 && t.out_acked == 1 && strcmp(t.out_cmd[0], "mr 7 team_marinesopfor autoassign") == 0);
    }
    /* the same message again: the commands are not taken twice */
    CHECK(session_on_message(&s, VEC_SERVER_MSG + 4, sizeof VEC_SERVER_MSG - 4));
    CHECK(s.cmds_taken == 2);
    /* truncated and garbage input must be rejected, never read out of bounds */
    for (uint32_t len = 0; len < sizeof VEC_SERVER_MSG - 4 - 1; len++) {
        Session t; session_init(&t, 1);
        (void)session_on_message(&t, VEC_SERVER_MSG + 4, len);
    }
    CHECK(session_build(&s, out, 8) == 0);
    /* a kill: a reliable `obit` command (ack 0, first number 1, one command, no snapshot) */
    {
        static const char cmd[] = "obit \"3\" \"17\" \"ak47_mp\" \"MOD_RIFLE_BULLET\" \"1\"";
        uint8_t m[96] = { 0, 0, 0, 0, 1, 0, 0, 0 };
        Session t;
        session_init(&t, 1);
        /* the count 1 and the length as 4-bit groups, each followed by a "more" bit */
        const unsigned len = sizeof cmd - 1, head = 1u | (len & 15u) << 5 | 1u << 9 | (len >> 4) << 10;
        m[8] = (uint8_t)head; m[9] = (uint8_t)(head >> 8);
        memcpy(m + 10, cmd, len);
        CHECK(session_on_message(&t, m, 10 + len + 1));
        CHECK(t.kill_seq == 1 && t.kills[0].killer == 3 && t.kills[0].victim == 17 && t.kills[0].headshot == 1 && t.kills[0].melee == 0);
    }
    printf("session: %s\n", fails ? "FAIL" : "PASS");
    printf("RESULT: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
