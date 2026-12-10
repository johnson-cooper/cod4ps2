/* How the view moves by itself: the scope's idle sway (steadied by holding the breath), the bob of walking, and the
 * bob that carries over to the sights. The formulas were worked out from the original game's own behaviour (the
 * CoD4x reference disassembly, BG_CalculateViewAngles and the bob helpers); nothing is copied. Portable C, no EE
 * calls, tested on the desktop (tests/assets/test_viewfeel.c). */
#ifndef COD4PS2_VIEWFEEL_H
#define COD4PS2_VIEWFEEL_H

#include <stddef.h>
#include <stdint.h>

/* One weapon's numbers (wfeel.tbl, written by cod4ps2-convert weapons). */
typedef struct {
    uint8_t scoped;   /* looks through a scope overlay: sniper rifles */
    uint8_t ads;      /* can aim down the sights */
    float ads_idle, hip_idle, ads_idle_speed, hip_idle_speed, idle_crouch, idle_prone, ads_bob, ads_view_bob;
} WeapFeel;

/* Parses wfeel.tbl into out[0..max): index 0 is weapon 1. Returns the count, 0 if the file is not that. */
unsigned feel_load(const uint8_t *file, size_t len, WeapFeel *out, unsigned max);

/* What carries over from frame to frame. */
typedef struct {
    float stance_idle;   /* the crouch and prone idle factor, eased towards its target */
    int32_t idle_t;      /* the idle clock: runs at the rate the breath allows */
} FeelState;

void feel_reset(FeelState *st);

typedef struct {
    const WeapFeel *w;   /* NULL: nothing sways */
    float ads;           /* weapon position fraction, 0 hip .. 1 sights */
    float hold_breath;   /* 1 breathing, towards 0 while held */
    float speed;         /* horizontal speed, units a second */
    float bob_phase;     /* the step phase in radians */
    int prone, crouch, sprint, dead;
    float dt;            /* seconds since the last call */
} FeelIn;

/* The view offset in degrees: out[0] pitch (positive looks down), out[1] yaw (counter-clockwise), out[2] roll. */
void feel_view(FeelState *st, const FeelIn *in, float out[3]);

/* The step phase of the server's bob cycle byte (0..255). */
float feel_phase(unsigned cycle);

/* The walking bob of the eye, in units: up and to the right. */
void feel_eye_bob(const FeelIn *in, float *up, float *right);


/* ---- recoil: the view kick and the gun kick of a shot, worked out from BG_WeaponFireRecoil and the view and gun
 * integrators of the original game ---- */

/* One weapon's recoil (wkick.tbl, WKK1). gun kick: pitch min, max, yaw min, max, accel, speed max, speed decay,
 * static decay; view kick: pitch min, max, yaw min, max, centre speed; the first set for the sights, the second for
 * the hip; then the gun's largest pitch and yaw. */
typedef struct {
    float ads_gk[8], ads_vk[5], hip_gk[8], hip_vk[5], max_pitch, max_yaw;
} WeapKick;

unsigned kick_load(const uint8_t *file, size_t len, WeapKick *out, unsigned max);

typedef struct {
    float vk_vel[3], vk_ang[3];   /* view kick: speed and angle, degrees */
    float gk_vel[2], gk_pos[3];   /* gun kick of the viewmodel: pitch and yaw */
    float gk_acc;                 /* time not yet stepped */
    uint32_t rng;
} KickState;

void kick_reset(KickState *k);

/* A shot: adds the weapon's random kick. ads is the weapon position fraction (0 hip .. 1 sights). */
void kick_fire(KickState *k, const WeapKick *w, float ads);

/* Moves the kick on by dt seconds (in steps of at most 5 ms for the view and 5 ms for the gun, as the original). */
void kick_step(KickState *k, const WeapKick *w, float ads, float dt);

#endif
