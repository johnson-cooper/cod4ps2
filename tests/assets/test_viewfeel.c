/* Desktop check of src/sim/viewfeel.c: the sway stops with the breath, stays inside its amount, and the walking bob follows its formula. */
#include "sim/viewfeel.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    WeapFeel sniper = { 1, 1, 90.0f, 40.0f, 0.9f, 0.5f, 0.5f, 0.2f, 0.35f, 0.0f };
    FeelState st;
    FeelIn in;
    memset(&in, 0, sizeof in);
    in.w = &sniper; in.ads = 1.0f; in.hold_breath = 1.0f; in.dt = 0.033f;
    feel_reset(&st);
    float lo[2] = { 0, 0 }, hi[2] = { 0, 0 }, o[3];
    for (int i = 0; i < 3000; i++) {   /* 100 seconds of breathing */
        feel_view(&st, &in, o);
        for (int k = 0; k < 2; k++) { if (o[k] < lo[k]) lo[k] = o[k]; if (o[k] > hi[k]) hi[k] = o[k]; }
    }
    const float limit = 90.0f * 0.01f + 0.001f;   /* amount * 0.01 degrees at the sights, standing */
    CHECK(hi[0] <= limit && lo[0] >= -limit && hi[1] <= limit && lo[1] >= -limit);
    CHECK(hi[0] > 0.8f * limit && lo[0] < -0.8f * limit);   /* it really swings that far */
    CHECK(hi[1] > 0.8f * limit && lo[1] < -0.8f * limit);

    in.hold_breath = 0.0f;   /* the breath held: nothing moves, and the clock stands still */
    const int32_t t = st.idle_t;
    for (int i = 0; i < 100; i++) { feel_view(&st, &in, o); CHECK(o[0] == 0.0f && o[1] == 0.0f); }
    CHECK(st.idle_t == t);

    in.hold_breath = 1.0f; in.ads = 0.0f;   /* at the hip a scoped weapon does not sway */
    feel_view(&st, &in, o);
    CHECK(o[0] == 0.0f && o[1] == 0.0f && o[2] == 0.0f);

    in.ads = 1.0f; in.crouch = 1;   /* crouched: the idle factor eases from 1 to 0.5 over a second, not at once */
    feel_reset(&st);
    feel_view(&st, &in, o);
    CHECK(st.stance_idle > 0.98f && st.stance_idle < 1.0f);
    for (int i = 0; i < 40; i++) feel_view(&st, &in, o);
    CHECK(fabsf(st.stance_idle - 0.5f) < 1e-6f);

    {   /* walking with an ordinary rifle: no sway of the view, a bob on the eye */
        WeapFeel rifle = { 0, 1, 0, 0, 1, 1, 1, 1, 0.5f, 0.0f };
        in.w = &rifle; in.crouch = 0; in.ads = 1.0f; in.speed = 190.0f;
        in.bob_phase = feel_phase(64);
        feel_view(&st, &in, o);
        CHECK(o[0] == 0.0f && o[1] == 0.0f);   /* its aiming view bob multiplier is 0 */
        float up, right;
        feel_eye_bob(&in, &up, &right);
        CHECK(fabsf(right - 190.0f * 0.007f * sinf(in.bob_phase)) < 1e-4f);
        CHECK(fabsf(up) <= 1.33f * 0.75f * 1.2f + 1e-4f);
        in.speed = 0.0f;   /* standing still: no bob */
        feel_eye_bob(&in, &up, &right);
        CHECK(up == 0.0f && right == 0.0f);
        in.speed = 600.0f; in.sprint = 1;   /* the eye never bobs more than 8 units */
        feel_eye_bob(&in, &up, &right);
        CHECK(fabsf(right) <= 8.0f && fabsf(up) <= 8.0f * 1.2f);
    }

    {   /* the table */
        uint8_t file[6 + 33 * 2];
        memset(file, 0, sizeof file);
        memcpy(file, "WFL1", 4);
        file[4] = 2;
        file[6] = 3;   /* scoped, can aim */
        const float v[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
        memcpy(file + 7, v, sizeof v);
        WeapFeel out[4];
        CHECK(feel_load(file, sizeof file, out, 4) == 2);
        CHECK(out[0].scoped == 1 && out[0].ads == 1 && out[0].ads_idle == 1.0f && out[0].ads_view_bob == 8.0f);
        CHECK(out[1].scoped == 0);
        CHECK(feel_load(file, 10, out, 4) == 0);
    }
    {   /* recoil: the numbers of an assault rifle from the converter's output (see wkick.tbl) */
        WeapKick m4 = { { 5, 15, -5, 10, 800, 2000, 32, 40 }, { -30, 60, 60, -60, 1500 }, { 5, 15, -5, 5, 800, 2000, 16, 20 }, { -30, 60, 60, -60, 1500 }, 8, 25 };
        KickState k;
        kick_reset(&k);
        kick_fire(&k, &m4, 0.0f);
        float peak_v = 0, peak_g = 0;
        for (int i = 0; i < 400; i++) {   /* 2 seconds in 5 ms steps */
            kick_step(&k, &m4, 0.0f, 0.005f);
            if (fabsf(k.vk_ang[0]) > peak_v) peak_v = fabsf(k.vk_ang[0]);
            if (fabsf(k.gk_pos[0]) > peak_g) peak_g = fabsf(k.gk_pos[0]);
            CHECK(fabsf(k.vk_ang[0]) <= 10.0f && fabsf(k.gk_pos[0]) <= 8.0f + 0.001f);
        }
        printf("recoil: view kick peak %.3f deg, gun kick peak %.3f deg, after 2 s: view %.3f gun %.3f\n", (double)peak_v, (double)peak_g, (double)k.vk_ang[0], (double)k.gk_pos[0]);
        CHECK(k.vk_ang[0] == 0.0f && k.gk_pos[0] == 0.0f);   /* it settles back */
        kick_reset(&k);
        for (int i = 0; i < 10; i++) kick_fire(&k, &m4, 0.0f);   /* many shots: capped at 10 degrees */
        for (int i = 0; i < 40; i++) kick_step(&k, &m4, 0.0f, 0.005f);
        CHECK(fabsf(k.vk_ang[0]) <= 10.0f);
        uint8_t kf[6 + sizeof(WeapKick) * 2];
        memset(kf, 0, sizeof kf);
        memcpy(kf, "WKK1", 4);
        kf[4] = 2;
        memcpy(kf + 6, &m4, sizeof m4);
        WeapKick ko[3];
        CHECK(kick_load(kf, sizeof kf, ko, 3) == 2 && ko[0].max_yaw == 25.0f && ko[0].ads_vk[4] == 1500.0f);
    }
    printf(fails ? "RESULT: FAIL\n" : "RESULT: PASS\n");
    return fails ? 1 : 0;
}
