#include "sim/viewfeel.h"

#include <math.h>
#include <string.h>

#define TAU 6.28318531f
#define HALF_PI 1.57079633
#define BOB_MAX 8.0f   /* bg_bobMax: the most the eye bobs */

/* bg_bobAmplitude Standing, Ducked, Prone, Sprinting: sideways, up */
static const float k_bob[4][2] = { { 0.007f, 0.007f }, { 0.0075f, 0.0075f }, { 0.02f, 0.005f }, { 0.02f, 0.014f } };

static int bob_row(const FeelIn *in) { return in->prone ? 2 : in->crouch ? 1 : in->sprint ? 3 : 0; }
static float lerpf(float a, float b, float t) { return (b - a) * t + a; }
static float minf(float a, float b) { return b < a ? b : a; }

unsigned feel_load(const uint8_t *file, size_t len, WeapFeel *out, unsigned max)
{
    if (len < 6u || memcmp(file, "WFL1", 4) != 0) return 0;
    unsigned n = (unsigned)file[4] | (unsigned)file[5] << 8;
    if (len < 6u + 33u * n) return 0;
    if (n > max) n = max;
    const uint8_t *p = file + 6;
    for (unsigned i = 0; i < n; i++, p += 33) {
        float v[8];
        memcpy(v, p + 1, sizeof v);   /* little-endian f32 on both the PC and the EE */
        out[i].scoped = p[0] & 1u;
        out[i].ads = (p[0] >> 1) & 1u;
        out[i].ads_idle = v[0]; out[i].hip_idle = v[1]; out[i].ads_idle_speed = v[2]; out[i].hip_idle_speed = v[3];
        out[i].idle_crouch = v[4]; out[i].idle_prone = v[5]; out[i].ads_bob = v[6]; out[i].ads_view_bob = v[7];
    }
    return n;
}

void feel_reset(FeelState *st)
{
    st->stance_idle = 1.0f;
    st->idle_t = 0;
}

float feel_phase(unsigned cycle) { return (float)(cycle & 255u) * (TAU / 255.0f) + TAU; }

/* up and down 0.75 * (sin 2p + 0.2 sin (4p + quarter turn)): two steps to a cycle, the second harmonic making the foot-fall */
static float step_wave(float p) { return 0.75f * (sinf(2.0f * p) + 0.2f * (float)sin(4.0 * p + HALF_PI)); }

void feel_eye_bob(const FeelIn *in, float *up, float *right)
{
    const int r = bob_row(in);
    *up = minf(BOB_MAX, in->speed * k_bob[r][1]) * step_wave(in->bob_phase);
    *right = minf(BOB_MAX, in->speed * k_bob[r][0]) * sinf(in->bob_phase);
}

void feel_view(FeelState *st, const FeelIn *in, float out[3])
{
    out[0] = out[1] = out[2] = 0.0f;
    const WeapFeel *w = in->w;
    if (!w || in->dead) return;
    const float frac = in->ads, scale = in->hold_breath;
    const int r = bob_row(in);
    if (w->scoped) {
        /* the idle sway: the weapon's amount and speed, eased between hip and sights, scaled by how much breath there is */
        float amount, speed;
        if (w->ads) {
            amount = lerpf(w->hip_idle, w->ads_idle, frac);
            speed = lerpf(w->hip_idle_speed, w->ads_idle_speed, frac);
        } else if (w->hip_idle != 0.0f) {
            amount = w->hip_idle;
            speed = w->hip_idle_speed;
        } else {
            amount = 80.0f;
            speed = 1.0f;
        }
        const float target = in->prone ? w->idle_prone : in->crouch ? w->idle_crouch : 1.0f;
        if (frac != 0.0f && target != st->stance_idle) {   /* a change of stance settles over about two seconds */
            if (target > st->stance_idle) {
                st->stance_idle += 0.5f * in->dt;
                if (st->stance_idle > target) st->stance_idle = target;
            } else {
                const float lower = st->stance_idle - 0.5f * in->dt;
                st->stance_idle = lower > target ? lower : target;
            }
        }
        const float amp = amount * st->stance_idle * frac * scale;
        st->idle_t += (int32_t)(scale * in->dt * 1000.0f * speed);
        out[1] += sinf((float)st->idle_t * 0.0007f) * amp * 0.01f;
        out[0] += sinf((float)st->idle_t * 0.001f) * amp * 0.01f;

        /* the bob of walking with the scope up: sideways, up and a lean, all eased by the weapon's aiming bob factor */
        const float ph = in->bob_phase + 0.78539816f;
        const float base = 0.16f * in->speed;
        const float v = minf(10.0f, base * k_bob[r][1]), h = minf(10.0f, base * k_bob[r][0]);
        const float lean = minf(10.0f, base * 1.5f * k_bob[r][0]);
        float pitch = -(v * step_wave(ph)), yaw = -(h * sinf(ph)), roll = sinf(ph - 0.47123892f) * lean;
        if (roll > 0.0f) roll = 0.0f;   /* it only leans one way */
        if (frac != 0.0f) {
            const float k = 1.0f - (1.0f - w->ads_bob) * frac;
            pitch *= k; yaw *= k; roll *= k;
        }
        out[0] += pitch * frac;
        out[1] += yaw * frac;
        out[2] += roll * frac;
    }
    /* the bob that carries over to the sights of any weapon that has some */
    const float mult = frac * w->ads_view_bob;
    if (frac != 0.0f && w->ads_view_bob != 0.0f) {
        const float up = minf(45.0f, in->speed * k_bob[r][1]), side = minf(45.0f, in->speed * k_bob[r][0]);
        out[0] -= up * step_wave(in->bob_phase) * mult;
        out[1] -= side * sinf(in->bob_phase) * mult;
    }
}

/* ---- recoil ---- */

unsigned kick_load(const uint8_t *file, size_t len, WeapKick *out, unsigned max)
{
    if (len < 6u || memcmp(file, "WKK1", 4) != 0) return 0;
    unsigned n = (unsigned)file[4] | (unsigned)file[5] << 8;
    if (len < 6u + sizeof(WeapKick) * n) return 0;
    if (n > max) n = max;
    memcpy(out, file + 6, sizeof(WeapKick) * n);   /* 28 little-endian f32 each, as the struct lays them out */
    return n;
}

void kick_reset(KickState *k)
{
    memset(k, 0, sizeof *k);
    k->rng = 0x2545F491u;
}

static float kick_rand(KickState *k)
{
    k->rng ^= k->rng << 13; k->rng ^= k->rng >> 17; k->rng ^= k->rng << 5;
    return (float)(k->rng >> 8) * (1.0f / 16777216.0f);
}

void kick_fire(KickState *k, const WeapKick *w, float ads)
{
    if (!w) return;
    /* the view kick uses the sights' numbers only with the sights fully up, the gun kick as soon as they move */
    const float *vk = ads == 1.0f ? w->ads_vk : w->hip_vk;
    const float *gk = ads > 0.0f ? w->ads_gk : w->hip_gk;
    const float pitch = vk[0] + (vk[1] - vk[0]) * kick_rand(k);
    const float yaw = vk[2] + (vk[3] - vk[2]) * kick_rand(k);
    k->vk_vel[0] = -pitch;   /* a shot sets the view kick speed (the original assigns it), the gun kick adds */
    k->vk_vel[1] = yaw;
    k->vk_vel[2] = -0.5f * yaw;
    k->gk_vel[0] += gk[0] + (gk[1] - gk[0]) * kick_rand(k);
    k->gk_vel[1] += gk[2] + (gk[3] - gk[2]) * kick_rand(k);
}

/* One axis of the gun kick for dt seconds: the angle moves with its speed and stops at the limit, a pull towards
 * the middle (accel), a drag (decay) and a steady friction (stat) act on the speed, which is capped (vmax). */
static int gun_axis(float *pos, float *vel, float dt, float limit, float accel, float vmax, float decay, float stat)
{
    if (fabsf(*pos) < 0.25f && fabsf(*vel) < 1.0f) { *pos = 0.0f; *vel = 0.0f; return 1; }
    *pos += dt * *vel;
    if (*pos > limit) { *pos = limit; if (*vel > 0.0f) *vel = 0.0f; }
    else if (*pos < -limit) { *pos = -limit; if (*vel < 0.0f) *vel = 0.0f; }
    if (*pos > 0.0f) *vel -= accel * dt;
    else if (*pos < 0.0f) *vel += accel * dt;
    *vel -= decay * *vel * dt;
    if (*vel > 0.0f) { *vel -= stat * dt; if (*vel < 0.0f) *vel = 0.0f; }
    else { *vel += stat * dt; if (*vel > 0.0f) *vel = 0.0f; }
    if (*vel > vmax) *vel = vmax;
    else if (*vel < -vmax) *vel = -vmax;
    return 0;
}

void kick_step(KickState *k, const WeapKick *w, float ads, float dt)
{
    if (!w) return;
    float left = dt;
    const float centre = ads > 0.5f ? w->ads_vk[4] : w->hip_vk[4];
    while (left > 0.0f) {   /* the view kick, in steps of 5 ms at most */
        const float s = left < 0.005f ? left : 0.005f;
        left -= s;
        for (int i = 0; i < 3; i++) {
            float vel = k->vk_vel[i], ang = k->vk_ang[i];
            if (vel == 0.0f && ang == 0.0f) continue;
            if (ang != 0.0f) vel += (ang <= 0.0f ? 1.0f : -1.0f) * centre * s;
            float step = s * vel;
            if (step * ang < 0.0f) step *= 0.06f;   /* coming back is slow */
            const float next = ang + step;
            if (ang * next < 0.0f) { ang = 0.0f; vel = 0.0f; }
            else {
                ang = next;
                if (ang == 0.0f) vel = 0.0f;
                else if (fabsf(ang) > 10.0f) { ang = ang <= 0.0f ? -10.0f : 10.0f; vel = 0.0f; }
            }
            k->vk_vel[i] = vel; k->vk_ang[i] = ang;
        }
    }
    float gk[8];   /* the gun kick's dynamics blend between the hip's and the sights' as the weapon is raised */
    for (int i = 4; i < 8; i++) gk[i] = w->hip_gk[i] + (w->ads_gk[i] - w->hip_gk[i]) * ads;
    k->gk_acc += dt;
    int guard = 0;
    while (k->gk_acc >= 0.005f && guard++ < 40) {   /* the gun kick, in steps of 5 ms */
        k->gk_acc -= 0.005f;
        gun_axis(&k->gk_pos[0], &k->gk_vel[0], 0.005f, w->max_pitch, gk[4], gk[5], gk[6], gk[7]);
        gun_axis(&k->gk_pos[1], &k->gk_vel[1], 0.005f, w->max_yaw, gk[4], gk[5], gk[6], gk[7]);
    }
    if (guard >= 40) k->gk_acc = 0.0f;
}
