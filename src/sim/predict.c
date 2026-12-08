/* SPDX-License-Identifier: GPL-3.0-only */
#include "sim/predict.h"

#include <math.h>
#include <string.h>

void predict_reset(Predictor *p) { memset(p, 0, sizeof *p); }

void clock_snapshot(ViewClock *c, int32_t snap_time, int32_t span, uint32_t now)
{
    const int32_t seen = snap_time - (span > 0 && span < 200 ? span : 50) - (int32_t)now;
    const int32_t off = seen - c->offset;
    if (!c->have || off > CLOCK_SNAP || off < -CLOCK_SNAP) { c->have = 1; c->offset = seen; return; }
    int32_t step = off / 8;
    if (!step) step = off > 0 ? 1 : off < 0 ? -1 : 0;
    if (step > CLOCK_STEP) step = CLOCK_STEP;
    if (step < -CLOCK_STEP) step = -CLOCK_STEP;
    c->offset += step;
}

int32_t clock_time(const ViewClock *c, uint32_t now) { return (int32_t)now + c->offset; }

static int key_axis(float v, float length, int was)
{
    /* a direction counts from 22.5 degrees off the other axis (sin 0.38), a little easier to keep than to get */
    if (v > length * (was > 0 ? 0.34f : 0.42f)) return 1;
    if (v < -length * (was < 0 ? 0.34f : 0.42f)) return -1;
    return 0;
}

void move_keys(float lx, float ly, int *forward, int *right)
{
    const float length = sqrtf(lx * lx + ly * ly);
    if (length < 0.15f) { *forward = 0; *right = 0; return; }   /* full speed or nothing: a resting thumb must not walk */
    *forward = key_axis(ly, length, *forward);
    *right = key_axis(lx, length, *right);
}

void predict_sent(Predictor *p, const PmCmd *cmd)
{
    if (p->count && cmd->server_time <= p->cmds[(p->head + p->count - 1u) % PREDICT_CMDS].server_time) return;   /* time must advance */
    if (p->count == PREDICT_CMDS) { p->head = (p->head + 1u) % PREDICT_CMDS; p->count--; }
    p->cmds[(p->head + p->count) % PREDICT_CMDS] = *cmd;
    p->count++;
}

/* The server's state plus every unprocessed command up to `until`. */
static void replay_sent(const Predictor *p, const Clp *clp, const PmState *server, int32_t until, PmState *st)
{
    *st = *server;
    for (unsigned i = 0; i < p->count; i++) {
        const PmCmd *c = &p->cmds[(p->head + i) % PREDICT_CMDS];
        if (c->server_time <= st->command_time) {
            if (c->server_time == server->command_time) { st->jump_held = c->jump; st->prev_sprint = c->sprint; }   /* the snapshot does not carry these */
            continue;
        }
        if (c->server_time > until) break;
        pm_stand_run(clp, st, c);
    }
}

/* Carries on from the sent commands to `until` with the current input. */
static void advance(const Clp *clp, const PmCmd *live, int32_t until, PmState *st)
{
    if (until > st->command_time) {
        PmCmd c = *live;
        c.server_time = until;
        pm_stand_run(clp, st, &c);
    }
}

void predict_run(Predictor *p, const Clp *clp, const PmState *server, const PmCmd *live, PmState *out)
{
    int32_t now = live->server_time;
    if (now - server->command_time > PREDICT_MAX_AHEAD) {
        p->have_last = 0;
        p->cached = 0;
        p->correction = 0.0f;
        memset(p->error, 0, sizeof p->error);
        memset(p->error_from, 0, sizeof p->error_from);
        *out = *server;
        return;
    }
    /* the estimate of server time jitters: never run backwards, unless the jump is so large that the level restarted */
    if (p->have_last && now < p->last_time) {
        if (p->last_time - now < 500) now = p->last_time;
        else predict_reset(p);
    }
    if (now < server->command_time) now = server->command_time;

    const int32_t newest = p->count ? p->cmds[(p->head + p->count - 1u) % PREDICT_CMDS].server_time : 0;
    if (p->have_last && server->command_time != p->last_base) {
        /* a newer server state: see where it puts the moment drawn last, and hide the difference for a short while.
         * The commands up to that moment are replayed once and the replay then carried on from there. */
        const int32_t at = p->last_time > server->command_time ? p->last_time : server->command_time;
        PmState mid, then;
        replay_sent(p, clp, server, at, &mid);
        then = mid;
        advance(clp, live, at, &then);
        float d[3];
        for (int k = 0; k < 3; k++) d[k] = p->last_origin[k] - then.origin[k];
        p->correction = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (p->correction > 0.0f) {
            for (int k = 0; k < 3; k++) p->error_from[k] = p->error[k] + d[k];
            const float *e = p->error_from;
            if (sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]) > PREDICT_SNAP) memset(p->error_from, 0, sizeof p->error_from);
            p->error_time = p->last_time;
        }
        replay_sent(p, clp, &mid, now, &p->cache);
        p->cache_base = *server;
        p->cache_sent = newest;
        p->cached = newest <= now;
    } else if (!p->cached || newest != p->cache_sent || memcmp(server, &p->cache_base, sizeof *server) != 0) {
        replay_sent(p, clp, server, now, &p->cache);
        p->cache_base = *server;
        p->cache_sent = newest;
        p->cached = newest <= now;
    }
    *out = p->cache;
    advance(clp, live, now, out);

    {   /* the offset shrinks evenly to nothing over PREDICT_SMOOTH_MS */
        float keep = 1.0f - (float)(now - p->error_time) / (float)PREDICT_SMOOTH_MS;
        if (keep < 0.0f) keep = 0.0f;
        if (keep > 1.0f) keep = 1.0f;
        for (int k = 0; k < 3; k++) p->error[k] = p->error_from[k] * keep;
    }
    memcpy(p->last_origin, out->origin, sizeof p->last_origin);
    p->last_time = now;
    p->last_base = server->command_time;
    p->have_last = 1;
    for (int k = 0; k < 3; k++) out->origin[k] += p->error[k];
}
