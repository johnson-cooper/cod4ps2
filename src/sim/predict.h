/* CoD4PS2 - client-side prediction of the player's own movement: start from the server's newest state, replay the
 * commands it has not processed yet, then advance to "now" with the current input. Portable C.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PREDICT_H
#define COD4PS2_PREDICT_H

#include "sim/pm_stand.h"

#define PREDICT_CMDS 64          /* sent commands remembered: 3.2 s at 20 per second */
#define PREDICT_SNAP 64.0f       /* a correction larger than this (inches) is shown at once, not smoothed */
#define PREDICT_SMOOTH_MS 100    /* smaller corrections are blended away over this long */
#define PREDICT_MAX_AHEAD 1000   /* ms: with the server further behind than this (a stall), show its state and do not guess */

typedef struct {
    PmCmd cmds[PREDICT_CMDS];
    unsigned head, count;
    int have_last;
    int32_t last_time, last_base;   /* time of the last result; command_time of the state it was built from */
    float last_origin[3];           /* last unsmoothed result */
    float error[3];                 /* what is still added to the result to hide a correction */
    float error_from[3];            /* the offset when the newest correction arrived, and when that was */
    int32_t error_time;
    float correction;               /* size of the newest correction, inches (for the overlay and the tests) */
    /* the replay of the sent commands, kept until the server state or the commands change */
    int cached;
    PmState cache_base, cache;
    int32_t cache_sent;
} Predictor;

/* The server time to show and to stamp commands with, as an offset from this machine's clock. Snapshots do not arrive evenly,
 * so taking the time from the newest one alone makes it jump back and forth with every late or early packet; the offset instead
 * moves a few milliseconds per snapshot towards what each one says. A large difference (a new level) is taken at once. */
#define CLOCK_STEP 4       /* ms the offset may move per snapshot: less than a frame, so the time never runs backwards */
#define CLOCK_SNAP 250     /* ms: further out than this the offset is replaced */

typedef struct {
    int have;
    int32_t offset;        /* server time shown minus local milliseconds */
} ViewClock;

/* A snapshot of server time `snap_time`, `span` ms after the one before, arrived at local time `now`. */
void clock_snapshot(ViewClock *c, int32_t snap_time, int32_t span, uint32_t now);
/* One snapshot behind the newest, as far as arrivals have been even: the moment the other players are drawn at. */
int32_t clock_time(const ViewClock *c, uint32_t now);

/* The left stick (each -1..1) as the four direction keys CoD4x carries: each result is -1, 0 or 1. `forward` and `right` hold the
 * previous answer on entry, so a thumb resting between two directions does not flicker between them. */
void move_keys(float lx, float ly, int *forward, int *right);

void predict_reset(Predictor *p);
/* Records a command as sent to the server. */
void predict_sent(Predictor *p, const PmCmd *cmd);
/* `server` is the state of the newest snapshot; `live` is the input now, its server_time the time to predict to.
 * `out` gets the predicted state with the smoothed origin. */
void predict_run(Predictor *p, const Clp *clp, const PmState *server, const PmCmd *live, PmState *out);

#endif
