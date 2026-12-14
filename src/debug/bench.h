/* Development capture. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_BENCH_H
#define COD4PS2_BENCH_H

/* Combat load for the fixed-pose bench (cod4ps2/stress.txt): synthetic players, effects, a firing weapon and the HUD. */
typedef struct { unsigned players, firing, smokes, blasts, weapon; } BenchStress;

#ifdef COD4PS2_DEV
#include <gsKit.h>
#include "collision/clp.h"
#include "memory/arena.h"
#include "renderer/players.h"
void bench_init(Arena *scratch, int have_pose, const char *map);
void bench_cancel(void);
int bench_replaying(void);
int bench_replay_end(void);
void bench_restore(Camera *cam, PlayerPose *pose, unsigned *np, uint16_t *ids,
                   uint8_t *alive, uint8_t *hidden, uint8_t *skip);
void bench_capture(const Camera *cam, float fov, const PlayerPose *pose, unsigned np,
                   const uint16_t *ids, const uint8_t *hidden, const uint8_t *skip, int alive);
int bench_active(void);
int bench_fixed(void);
void bench_clip_candidate(uint32_t batch, unsigned tri, unsigned mask);
void bench_turn(float *yaw, float *pitch);
/* NULL unless stress.txt was read with a fixed-pose bench. It stays after the capture, frozen on its last frame,
 * so that the screenshot shows the same load. */
const BenchStress *bench_stress(void);
unsigned bench_stress_frame(void);
/* This frame's synthetic players, placed once around the first camera it is given. pose, ids and alive take 64. */
unsigned bench_stress_players(const Camera *cam, const Clp *clp, PlayerPose *pose, uint16_t *ids, uint8_t *alive);
void bench_stress_fx(GSGLOBAL *gs, const Camera *cam);
void bench_flip(GSGLOBAL *gs, const char *map, uint32_t start, uint32_t flip,
                int ready, int online, int alive, int overlay, int program, unsigned held, unsigned next);
#else
#define bench_init(...) ((void)0)
#define bench_cancel() ((void)0)
#define bench_replaying() 0
#define bench_replay_end() 0
#define bench_restore(...) ((void)0)
#define bench_capture(...) ((void)0)
#define bench_active() 0
#define bench_fixed() 0
#define bench_clip_candidate(...) ((void)0)
#define bench_stress() ((const BenchStress *)0)
#define bench_stress_frame() 0u
#define bench_stress_players(...) 0u
#define bench_stress_fx(...) ((void)0)
#define bench_flip(...) ((void)0)
#endif
#endif
