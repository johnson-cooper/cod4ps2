/* CoD4PS2 - Milestone 1 entry point.
 * SPDX-License-Identifier: GPL-3.0-only */
#include <debug.h>
#include <kernel.h>
#include <stdio.h>
#include <string.h>

#include "core/common.h"
#include "debug/overlay.h"
#include "debug/perf.h"
#include "debug/bench.h"
#include "debug/shot.h"
#include "collision/clp.h"
#include "collision/clp_trace.h"
#include "filesystem/fs.h"
#include "filesystem/loader.h"
#include "core/controls.h"
#include "filesystem/pak.h"
#include "memory/arena.h"
#include "platform/gfx.h"
#include "platform/frame_pace.h"
#include "platform/pad.h"
#include "platform/net_udp.h"
#include "platform/storage.h"
#include "network/cod4x.h"
#include "network/conn.h"
#include "network/huffman.h"
#include "network/master.h"
#include "network/session.h"
#include "renderer/fx.h"
#include "renderer/rms.h"
#include "renderer/scene.h"
#include "renderer/players.h"
#include "sim/predict.h"
#include "sim/viewfeel.h"
#include "renderer/viewmodel.h"
#include "renderer/vu1_world.h"
#include "platform/audio.h"
#include "ui/art.h"
#include "ui/hud.h"
#include "ui/menu.h"
#include "ui/profile.h"
#include "ui/progress.h"
#include "renderer/vu1.h"
#include <math.h>
static Predictor g_pred;   /* own movement ahead of the server */
static uint8_t g_wt_clip[256], g_wt_ammo[256], g_wt_prim[256], g_wt_move[256], g_wt_ads[256];
static uint8_t g_wt_fov[256], g_wt_zin[256], g_wt_zout[256];   /* aiming: field of view, and the fractions of the raise it zooms over */
static uint16_t g_wt_tin[256], g_wt_tout[256];                 /* ms to raise to the sights, and to lower */
static uint32_t g_sw_to, g_sw_until;   /* weapon switch in flight: the index asked for and the net time it is given up at */
/* The newest shell shock: what the server said hit us, when, and for how long. */
static uint8_t g_shock_kind;
static uint32_t g_shock_from, g_shock_ms;

static uint32_t shock_left(uint32_t now)
{
    return g_shock_kind && now - g_shock_from < g_shock_ms ? g_shock_ms - (now - g_shock_from) : 0u;
}

static unsigned g_upload_at = 0xffffu;   /* the next stat to send; past the end = nothing to send */
static int g_uploading;
static int g_slot_req;                 /* a d-pad action slot pressed since the last usercmd: 1..4 */
static uint16_t g_tapped;              /* knife, grenade and fire buttons pressed since the last usercmd: a tap is not lost */
#define PM_INTERMISSION 5u              /* the player state's type between the end of a match and the next */
#define ANNOUNCE_MS 3000       /* how long a server announcement stays at most ... */
#define ANNOUNCE_FADE_MS 1000  /* ... fading out over the last of it */
#define SWING_MS 450u                   /* how long the knife swing is shown */
#ifdef COD4PS2_DEV
static int g_dev_autoclass;
#endif
static WeapFeel *g_feel;   /* in the perm arena, not in the image: the image end is what the heap check counts */   /* wfeel.tbl: how each weapon sways and bobs (weapon n is entry n - 1) */
static unsigned g_feel_n;
static FeelState g_feel_st;
static WeapKick *g_kk;   /* wkick.tbl: the recoil of each weapon */
static unsigned g_kk_n;
static KickState g_kick_st;
static uint8_t g_wt_kind[256], g_wt_alt[256];   /* weapons.tbl: explosive kind and alternate-mode weapon */
static int g_sw_req;                   /* triangle pressed since the last usercmd */
static int g_stance, g_jump_block;     /* wanted stance: 0 stand, 1 crouch, 2 prone; a jump press that only stands up is not also a jump */
static int g_wt_ok;


#define SIM_HZ 60
#define SIM_DT (1.0f / SIM_HZ)
#define MAX_SIM_STEPS 5
#define TIMING_WINDOW 60

static void halt(const char *msg)
{
    printf("COD4PS2 FATAL: %s\n", msg);
    init_scr();   /* the debug console needs nothing of the renderer, which may not be up */
    scr_printf("\n\n  COD4PS2 STOPPED\n\n  %s\n\n  Data is read from: %s\n", msg, fs_root());
    for (;;)
        SleepThread();
}

static float ms_since(uint32_t t0) { return (float)(uint32_t)(ee_cycles() - t0) * 1000.0f / (float)EE_HZ; }

/* The level on the disc: cod4ps2/maps/<g_map>.{pak,points,rnd}; cod4ps2/map.txt may name another one than mp_shipment. */
static char g_map[40] = "mp_shipment";
static char g_map_failed[40];   /* a level whose files could not be loaded: not retried until the server moves on */
static int g_world_loaded;

static long read_map_file(const char *ext, Arena *a, void **out)
{
    char path[96];
    snprintf(path, sizeof path, "cod4ps2/maps/%s.%s", g_map, ext);
    return fs_read_file(path, a, out);
}

/* Loads the converter's map pack and validates it. With a file cod4ps2/selftest.txt (a development test, not needed for
 * play) it also checks point-contents answers against the golden file produced from cod4-decomp's collision code.
 * Results go to the log and the overlay. */
static void load_world(OverlayStats *os, Clp *clp, int *clp_ok)
{
    Arena *map = mem_arena(ARENA_MAP);
    void *pk = NULL, *gold = NULL;
    uint32_t t0 = ee_cycles();
    long psz = read_map_file("pak", map, &pk);
    float t_read = ms_since(t0);
    if (psz < 0) {
        snprintf(os->world_line, sizeof os->world_line, "WORLD NO PACK (%s)", fs_last_status());
        printf("world: %s\n", fs_last_status());
        return;
    }
    Pak pak;
    const char *err = NULL;
    t0 = ee_cycles();
    int ok = pak_open(&pak, pk, (size_t)psz, &err);
    float t_pak = ms_since(t0);
    if (!ok) {
        snprintf(os->world_line, sizeof os->world_line, "WORLD PACK REJECTED: %.60s", err);
        printf("world: pack rejected: %s\n", err);
        return;
    }
    t0 = ee_cycles();
    ok = clp_load(clp, &pak, &err);
    float t_clp = ms_since(t0);
    if (!ok) {
        snprintf(os->world_line, sizeof os->world_line, "WORLD CLP REJECTED: %.60s", err);
        printf("world: clp rejected: %s\n", err);
        return;
    }
    *clp_ok = 1;
    snprintf(os->world_line, sizeof os->world_line, "WORLD %ldKB %u BRUSHES %u NODES %u SPAWNS (%.0f+%.0f+%.0f MS)", psz / 1024,
             (unsigned)clp->n_brushes, (unsigned)clp->n_nodes, (unsigned)clp->n_spawns, t_read, t_pak, t_clp);
    printf("world: pack %ld B read %.1f ms, C4PK check %.1f ms, CLP validate %.1f ms; %u planes %u brushes %u nodes %u lb nodes %u spawns\n",
           psz, t_read, t_pak, t_clp, (unsigned)clp->n_planes, (unsigned)clp->n_brushes, (unsigned)clp->n_nodes,
           (unsigned)clp->n_lb_nodes, (unsigned)clp->n_spawns);

    const size_t gold_mark = arena_mark(map);   /* the golden points are only needed for the check: the memory is handed back afterwards */
#ifdef COD4PS2_DEV   /* the golden check is a development test: cod4ps2/selftest.txt */
    if (fs_read_file("cod4ps2/selftest.txt", map, &gold) < 0) {
        snprintf(os->golden_line, sizeof os->golden_line, "GOLDEN CHECK OFF");
        return;
    }
#else
    snprintf(os->golden_line, sizeof os->golden_line, "GOLDEN CHECK OFF");
    return;
#endif
    arena_reset_to(map, gold_mark);
    long gsz = read_map_file("points", map, &gold);
    if (gsz < 0) {
        snprintf(os->golden_line, sizeof os->golden_line, "NO GOLDEN FILE");
        return;
    }
    ClpGolden g;
    t0 = ee_cycles();
    ok = clp_golden_check(clp, gold, (uint32_t)gsz, &g, &err);
    float t_g = ms_since(t0);
    if (!ok) {
        snprintf(os->golden_line, sizeof os->golden_line, "GOLDEN BAD FILE: %.50s", err);
        return;
    }
    snprintf(os->golden_line, sizeof os->golden_line, "%s GOLDEN %u PTS %u MISMATCH (%.0f MS)", g.mismatches ? "MISMATCH" : "GOLDEN OK",
             (unsigned)g.points, (unsigned)g.mismatches, t_g);
    if (g.mismatches) {
        printf("golden: %u of %u points differ; first #%u at (%g %g %g) want %d got %d\n", (unsigned)g.mismatches, (unsigned)g.points,
               (unsigned)g.first_bad, (double)g.first_bad_p[0], (double)g.first_bad_p[1], (double)g.first_bad_p[2],
               (int)g.first_bad_want, (int)g.first_bad_got);
    }
    printf("golden: %u points (%u nonzero in oracle), %u mismatches, %.1f ms\n", (unsigned)g.points, (unsigned)g.nonzero,
           (unsigned)g.mismatches, t_g);
    arena_reset_to(map, gold_mark);
}

static Rms g_rms_data;


/* Loads the render mesh pack. Needs the collision data (spawns) for the tour; returns 1 if the world mesh is active. */
/* 1 when solid world brushes block the line from the eye to every sampled point of a body, so it need not be drawn.
 * Only SOLID brushes count: anything doubtful (clips, glass, terrain, props) leaves the player visible. */
static int player_sample_blocked(const Clp *clp, const float eye[3], const PlayerPose *p, int k, int clear, uint32_t *hint, unsigned *walked)
{
    const float top = p->stance == PLAYER_STAND ? 66.0f : p->stance == PLAYER_CROUCH ? 48.0f : 18.0f;
    const int lying = p->stance == PLAYER_PRONE || p->stance == PLAYER_DEAD;
    float yc = 0.0f, ys = 0.0f;   /* only a lying body uses its facing: sinf and cosf are soft-float double maths on the EE */
    if (lying) { yc = cosf(p->yaw * 0.017453292f); ys = sinf(p->yaw * 0.017453292f); }
    float dx = p->origin[0] - eye[0], dy = p->origin[1] - eye[1];
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 64.0f) return 0;
    dx /= len; dy /= len;
    /* head, middle, feet, then the two sides (across the line of sight, or along a lying body) */
    const float ax = lying ? yc * 46.0f : -dy * 20.0f, ay = lying ? ys * 46.0f : dx * 20.0f;
    const float at[5][3] = { { 0, 0, top }, { 0, 0, top * 0.55f }, { 0, 0, 8.0f }, { ax, ay, top * 0.6f }, { -ax, -ay, top * 0.6f } };
    const float end[3] = { p->origin[0] + at[k][0], p->origin[1] + at[k][1], p->origin[2] + at[k][2] };
    return clp_sight_blocked(clp, eye, end, 1, clear, hint, walked);
}

/* The hidden-player checks. A player is hidden when all five lines are blocked. They are done a line at a time so that
 * they can fill the waits for VU1, and only so many a frame: a player who is not reached keeps the last answer.
 *
 * SIGHT_LINE_BUDGET is the switch, off (0) by default: every player is checked every frame. Set (8 was tried), a hidden
 * player's answer is kept for up to SIGHT_MAX_AGE frames: it is looked at again by then whatever that costs, so one who
 * steps out shows at most SIGHT_MAX_AGE - 1 frames later than without the budget (100 ms at 30 FPS). Everyone else is
 * looked at again in turn, the longest unanswered first, while the tree walks for them are under the budget (a line
 * stopped by what stopped it last time costs no walk). A player not listed the frame before is drawn until checked.
 * Off because in PCSX2 it saved under 0.15 ms of a frame: with the remembered blockers the traces fit the VU1 waits.
 * Client side drawing only. */
#ifndef SIGHT_LINE_BUDGET
#define SIGHT_LINE_BUDGET 0u
#endif
#define SIGHT_MAX_AGE 4u
#define SIGHT_MEMO 256u
static struct {
    const Clp *clp;
    const PlayerPose *pose;
    float eye[3];
    unsigned n, at;
    unsigned queued, due, walked;   /* players in `order`; how many of its first are checked whatever the budget; walks for the rest */
    int sample, clear;              /* clear: no brush holds the eye (clp_sight_clear) */
    uint32_t frame;
    uint16_t order[SESSION_ENTS];
    const uint16_t *num;            /* entity numbers of pose[] */
    uint8_t hidden[SESSION_ENTS];
    uint8_t skip[SESSION_ENTS];   /* hidden last frame and not due for a new look: stays hidden without a trace */
} g_seek;
static struct { uint32_t listed, checked, hint[5]; uint16_t num; } g_memo[SIGHT_MEMO];   /* by entity number */
static ClpSight g_sight_near;
static int g_trace_stagger;   /* from the options menu: players hidden behind walls are looked for every other frame */
static int g_tg_body, g_tg_clip;   /* the two VU0 options as they are now (timing overlay: SELECT+LEFT body, SELECT+RIGHT clip) */

/* For another map: brush numbers and the brushes near the eye are the old one's. */
static void seek_reset(void)
{
    memset(g_memo, 0, sizeof g_memo);
    memset(&g_sight_near, 0, sizeof g_sight_near);
}

/* Queues this frame's checks, the longest unanswered first. was_hidden is by entity number; g_seek.skip is set. */
static void seek_begin(const Clp *clp, const PlayerPose *pose, const uint16_t *num, unsigned n, const uint8_t *was_hidden)
{
    uint32_t rank[SESSION_ENTS];
    g_seek.clp = clp;
    g_seek.pose = pose;
    g_seek.num = num;
    g_seek.n = n;
    g_seek.at = g_seek.queued = g_seek.due = g_seek.walked = 0;
    g_seek.sample = 0;
    g_seek.frame++;
    g_seek.clear = n ? clp_sight_clear(clp, &g_sight_near, g_seek.eye, 1) : 0;
    for (unsigned i = 0; i < n; i++) {
        const unsigned k = num[i] % SIGHT_MEMO;
        if (!g_memo[k].listed || g_memo[k].num != num[i]) {
            g_memo[k].num = num[i];
            g_memo[k].listed = g_memo[k].checked = 0;
            for (int j = 0; j < 5; j++) g_memo[k].hint[j] = CLP_NO_HINT;
        }
        const int known = g_memo[k].checked && g_memo[k].listed + 1u == g_seek.frame;
        g_memo[k].listed = g_seek.frame;
        uint32_t age = known ? g_seek.frame - g_memo[k].checked : 0xffffu;
        if (age > 0xffffu) age = 0xffffu;
        if (!SIGHT_LINE_BUDGET) g_seek.hidden[i] = g_seek.skip[i];
        else g_seek.hidden[i] = (uint8_t)(known && was_hidden[num[i] & 1023u]);
        const int due = !SIGHT_LINE_BUDGET || (g_seek.hidden[i] && age >= SIGHT_MAX_AGE);
        if (g_seek.skip[i] && !(SIGHT_LINE_BUDGET && due)) continue;
        const uint32_t r = SIGHT_LINE_BUDGET ? (uint32_t)due << 16 | age : 0u;
        unsigned at = g_seek.queued++;
        while (at && rank[at - 1u] < r) { rank[at] = rank[at - 1u]; g_seek.order[at] = g_seek.order[at - 1u]; at--; }
        rank[at] = r;
        g_seek.order[at] = (uint16_t)i;
        g_seek.due += (unsigned)due;
    }
}

static int seek_step(void)
{
    if (g_seek.at >= g_seek.queued) return 0;
    const int due = g_seek.at < g_seek.due;
    const unsigned budget = SIGHT_LINE_BUDGET;
    if (g_seek.sample == 0 && !due && g_seek.walked >= budget) return 0;
    const uint32_t t0 = ee_cycles();
    const uint32_t s0 = clp_stat[0], s1 = clp_stat[1], s2 = clp_stat[2], s3 = clp_stat[3];
    const unsigned i = g_seek.order[g_seek.at], k = g_seek.num[i] % SIGHT_MEMO;
    perf_add(PERF_NTRACE, 1u);
    unsigned walked = 0;
    const int blocked = player_sample_blocked(g_seek.clp, g_seek.eye, &g_seek.pose[i], g_seek.sample, g_seek.clear, &g_memo[k].hint[g_seek.sample], &walked);
    if (!due) g_seek.walked += walked;
    if (!blocked || ++g_seek.sample == 5) {
        perf_add(PERF_NSEEK, 1u);
        g_seek.hidden[i] = (uint8_t)blocked;
        g_memo[k].checked = g_seek.frame;
        g_seek.at++;
        g_seek.sample = 0;
    }
    perf_add(PERF_TRACE, ee_cycles() - t0);
    perf_add(PERF_CN0, clp_stat[0] - s0); perf_add(PERF_CN1, clp_stat[1] - s1); perf_add(PERF_CN2, clp_stat[2] - s2); perf_add(PERF_CN3, clp_stat[3] - s3);
    return 1;
}

/* The left stick as movement, set once a frame. Our own protocol carries it as it is; CoD4x only knows four direction keys, each
 * at full speed, and the prediction has to move exactly as the server will. */
static int8_t g_move_forward, g_move_right;

static void move_input(const PadState *pad, int keys)
{
    static int forward, right;
    if (keys) {
        move_keys(pad->lx, pad->ly, &forward, &right);
        g_move_forward = (int8_t)(forward * 127);
        g_move_right = (int8_t)(right * 127);
    } else {
        forward = right = 0;
        g_move_forward = (int8_t)(pad->ly * 127.0f);
        g_move_right = (int8_t)(pad->lx * 127.0f);
    }
}

/* The movement part of the input now, as the server will read it from the usercmd. */
static PmCmd move_cmd(const PadState *pad, const Session *s, float yaw_deg, int32_t server_time)
{
    PmCmd c;
    memset(&c, 0, sizeof c);
    c.forward = g_move_forward;
    c.right = g_move_right;
    c.jump = (uint8_t)((pad->down & PB_CROSS) && !g_jump_block);
    c.crouch = (uint8_t)(g_stance == 1);
    c.prone = (uint8_t)(g_stance == 2);
    c.sprint = (uint8_t)((pad->down & PB_L3) != 0);
    c.yaw_deg = yaw_deg;
    c.server_time = server_time;
    {   /* the held weapon slows the player, aiming slows more; the server may scale both */
        const unsigned w = s->ps_weapon < 256u ? s->ps_weapon : 0u;
        float k = 1.0f;
        if (w && (pad->down & PB_L2)) k = 0.4f * (g_wt_ads[w] ? (float)g_wt_ads[w] * 0.01f : 1.0f);   /* aiming walks */
        else if (w && g_wt_move[w]) k = (float)g_wt_move[w] * 0.01f;
        if (s->pm_flags & (1u << 16)) k *= 0.4f;   /* shell shock */
        c.speed_scale = k * s->move_speed_scale * (float)s->speed * (1.0f / 190.0f);
    }
    return c;
}

/* 1 while the player moves in a way pm_stand covers: alive and normal, not mantling, on a ladder or frozen. */
static int can_predict(const Session *s);

/* Aiming down sights, advanced on the client every frame. The server's fraction only arrives with each snapshot (about 20 a
 * second), so drawing it directly steps visibly. The button starts the raise at once, at the weapon's own speed; if the server
 * still disagrees after it has had time to answer (it refused: empty magazine, a state this client does not know), follow it. */
static float g_aim;                /* 0 at the hip, 1 on the sights */
static float g_aim_fov = 65.0f;    /* the horizontal field of view that goes with it */

static void aim_update(const Session *s, const PadState *pad, int alive, float dt, uint32_t now)
{
    static int was_held, rising;
    static uint32_t since;
    const unsigned w = s->ps_weapon < 256u ? s->ps_weapon : 0u;
    if (!alive || !w) { g_aim = 0.0f; g_aim_fov = 65.0f; was_held = 0; return; }
    const unsigned ws = (unsigned)s->weapon_state;
    const int busy = (ws >= 1u && ws <= 4u) || (ws >= 7u && ws <= 24u);   /* switching, reloading, knifing, throwing, sprinting */
    const int held = (pad->down & PB_L2) && !busy;
    if (held != was_held) { was_held = held; since = now; }
    const float tin = g_wt_tin[w] ? (float)g_wt_tin[w] : 250.0f, tout = g_wt_tout[w] ? (float)g_wt_tout[w] : 250.0f;
    float target = held ? 1.0f : 0.0f;
    const float server = s->ads_frac < 0.0f ? 0.0f : (s->ads_frac > 1.0f ? 1.0f : s->ads_frac);
    if ((float)(now - since) > (held ? tin : tout) + 250.0f && fabsf(server - target) > 0.5f) target = server;
    if (target > g_aim) { rising = 1; g_aim += dt * 1000.0f / tin; if (g_aim > target) g_aim = target; }
    else if (target < g_aim) { rising = 0; g_aim -= dt * 1000.0f / tout; if (g_aim < target) g_aim = target; }
    /* the zoom runs over the last part of the raise (and the first part of the lowering), as set by the weapon */
    const unsigned frac = rising ? g_wt_zin[w] : g_wt_zout[w];
    const float part = frac ? (float)frac * 0.01f : 1.0f;
    float z = (g_aim - (1.0f - part)) / part;
    z = z < 0.0f ? 0.0f : (z > 1.0f ? 1.0f : z);
    g_aim_fov = 65.0f + ((g_wt_fov[w] ? (float)g_wt_fov[w] : 65.0f) - 65.0f) * z;
}

static int can_predict(const Session *s)
{
    return s->pm_type == 0u && !s->follow && !(s->pm_flags & ((1u << 2) | (1u << 3) | (1u << 11)));
}

static void server_move_state(const Session *s, PmState *ps)
{
    memset(ps, 0, sizeof *ps);
    memcpy(ps->origin, s->origin, sizeof ps->origin);
    memcpy(ps->velocity, s->velocity, sizeof ps->velocity);
    memcpy(ps->old_velocity, s->old_velocity, sizeof ps->old_velocity);
    ps->grounded = s->ground_entity != 1023u;
    ps->command_time = s->command_time;
    if (s->perks & 0x400u) ps->sprint_max = 8000;   /* Extreme Conditioning: twice the sprint (perk_sprintMultiplier) */
    ps->jump_time = s->jump_time;
    ps->prone = (s->pm_flags & 1u) != 0;
    ps->crouched = !ps->prone && (s->pm_flags & 2u) != 0;
    ps->sprinting = (s->pm_flags & (1u << 15)) != 0;
    ps->sprint_start = s->sprint_start;
    ps->sprint_end = s->sprint_end;
    ps->sprint_start_max = s->sprint_start_max;
    ps->sprint_delay = s->sprint_delay;
    ps->sprint_up_required = s->sprint_up_required;
}

static int load_render(GSGLOBAL *gs, OverlayStats *os, const Clp *clp)
{
    Arena *map = mem_arena(ARENA_MAP);
    void *pk = NULL;
    uint32_t t0 = ee_cycles();
    long psz = read_map_file("rnd", map, &pk);
    float t_read = ms_since(t0);
    if (psz < 0) {
        snprintf(os->render_line, sizeof os->render_line, "RENDER NO PACK (%s)", fs_last_status());
        printf("render: %s\n", fs_last_status());
        return 0;
    }
    Pak pak;
    const char *err = NULL;
    t0 = ee_cycles();
    int ok = pak_open(&pak, pk, (size_t)psz, &err);
    float t_pak = ms_since(t0);
    if (!ok) {
        snprintf(os->render_line, sizeof os->render_line, "RENDER PACK REJECTED: %.50s", err);
        printf("render: pack rejected: %s\n", err);
        return 0;
    }
    t0 = ee_cycles();
    ok = rms_load(&g_rms_data, &pak, &err);
    float t_rms = ms_since(t0);
    if (!ok) {
        snprintf(os->render_line, sizeof os->render_line, "RENDER REJECTED: %.50s", err);
        printf("render: rms rejected: %s\n", err);
        return 0;
    }
    snprintf(os->render_line, sizeof os->render_line, "RENDER %ldKB %u TRIS %u BATCHES (%.0f+%.0f+%.0f MS)", psz / 1024,
             (unsigned)(g_rms_data.n_indices / 3), (unsigned)g_rms_data.n_batches, t_read, t_pak, t_rms);
    printf("render: pack %ld B read %.1f ms, C4PK check %.1f ms, RMS validate %.1f ms; %u batches %u verts %u tris %u materials\n", psz, t_read,
           t_pak, t_rms, (unsigned)g_rms_data.n_batches, (unsigned)g_rms_data.n_verts, (unsigned)(g_rms_data.n_indices / 3),
           (unsigned)g_rms_data.n_materials);
    return scene_set_world(gs, &g_rms_data, clp, mem_arena(ARENA_PERM));
}

/* A label of the server's HUD. Most are references into the game's string files ("MP_MATCH_STARTING_IN"), which we
 * do not have: the words of the reference are shown. Left out are the names of the two sides (the score bar has
 * their icons) and the mode hints, whose words are not in the reference. */
static void hud_label(const char *in, char *out, size_t cap)
{
    if (in[0] == '&' || in[0] == '@') in++;
    const size_t len = strlen(in);
    int reference = strchr(in, '_') != NULL && strchr(in, ' ') == NULL;
    for (size_t i = 0; reference && i < len; i++)
        if (in[i] >= 'a' && in[i] <= 'z') reference = 0;
    if (!reference) { snprintf(out, cap, "%s", in); return; }
    if ((len > 5 && strcmp(in + len - 5, "_NAME") == 0) || (len > 6 && strcmp(in + len - 6, "_SHORT") == 0)
        || (len > 5 && strcmp(in + len - 5, "_HINT") == 0)) { out[0] = 0; return; }
    const char *p = strchr(in, '_') + 1;
    snprintf(out, cap, "%s", p);
    for (char *c = out; *c; c++) {
        if (*c == '_') *c = ' ';
        else if (c != out && *c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
    }
}

static Profile g_profile;
static int g_profile_changed;          /* not yet written to disc */

/* `stat "index" "value"`: the server's news about the player's own stats. */
static void note_stat(const char *t, uint32_t len)
{
    long v[2] = { 0, 0 };
    uint32_t i = 5;
    for (int k = 0; k < 2; k++) {
        while (i < len && t[i] != '-' && (t[i] < '0' || t[i] > '9')) i++;
        long sign = 1, x = 0;
        if (i < len && t[i] == '-') { sign = -1; i++; }
        if (i >= len) return;
        while (i < len && t[i] >= '0' && t[i] <= '9' && x < 100000000L) x = x * 10 + (t[i++] - '0');
        v[k] = sign * x;
    }
    if (profile_get(&g_profile, (int)v[0]) != (int32_t)v[1]) { profile_set(&g_profile, (int)v[0], (int32_t)v[1]); g_profile_changed = 1; }
}

static void profile_save(void)
{
    static char text[6144];
    char path[160];
    snprintf(path, sizeof path, "%scod4ps2/profile.txt", fs_root());
    const size_t n = profile_write(&g_profile, text, sizeof text);
    FILE *f = fopen(path, "wb");
    const int ok = f && fwrite(text, 1, n, f) == n;
    if (f) fclose(f);
    printf("profile: %s %u bytes\n", ok ? "saved" : "NOT saved,", (unsigned)n);
    g_profile_changed = 0;
}

/* The servers joined so far, which the server browser lists. */
static void servers_save(void)
{
    static char text[BROWSER_SAVED_MAX * 24];
    char path[160];
    snprintf(path, sizeof path, "%scod4ps2/servers.txt", fs_root());
    const size_t n = browser_save_text(text, sizeof text);
    FILE *f = fopen(path, "wb");
    const int ok = f && fwrite(text, 1, n, f) == n;
    if (f) fclose(f);
    printf("browser: server list %s\n", ok ? "saved" : "NOT saved");
}

/* One numbered stat of the profile, for the block a CoD4x server asks for. */
static int32_t profile_stat(void *ctx, int index) { return profile_get((const Profile *)ctx, index); }

/* What the join screen says: which server, how far the join has come, and what a CoD4x game state told us. */
static void join_status(const NetAddr4 *to, int net_ready, int started, const Conn *conn, const Cod4x *x4, int can_play)
{
    char line[MENU_JOIN_LINES][64];
    memset(line, 0, sizeof line);
    snprintf(line[0], sizeof line[0], "SERVER %u.%u.%u.%u:%u", to->ip[0], to->ip[1], to->ip[2], to->ip[3], to->port);
    if (!net_ready || !started) {
        snprintf(line[2], sizeof line[2], "WAITING FOR THE NETWORK");
        if (!net_ready) snprintf(line[3], sizeof line[3], "%.47s", net_status());
    }
    else if (conn->state == CONN_FAILED) {
        snprintf(line[2], sizeof line[2], "%.47s", conn->error);
        snprintf(line[3], sizeof line[3], "TRYING AGAIN");
    } else if (conn->state != CONN_COD4X) snprintf(line[2], sizeof line[2], "ASKING THE SERVER");
    else if (x4->state == X4_FAILED) {
        snprintf(line[2], sizeof line[2], "COULD NOT JOIN THIS COD4X SERVER");
        snprintf(line[3], sizeof line[3], "%.47s", x4->error);
        if (strlen(x4->error) > 47) snprintf(line[4], sizeof line[4], "%s", x4->error + 47);
    } else if (x4->state == X4_GAMESTATE || x4->state == X4_LIVE) {
        const int live = x4->state == X4_LIVE;
        const X4Gamestate *g = &x4->gs;
        snprintf(line[1], sizeof line[1], live ? (can_play && !g->pure ? "COD4X: ENTERING THE MATCH" : "COD4X: CONNECTED, NOT IN THE MATCH") : "COD4X: GAME STATE RECEIVED");
        snprintf(line[2], sizeof line[2], "NAME          %s", g->hostname);
        snprintf(line[3], sizeof line[3], "MAP           %s", g->map);
        snprintf(line[4], sizeof line[4], "MODE          %s", g->gametype);
        snprintf(line[5], sizeof line[5], "MAX PLAYERS   %ld", (long)g->max_clients);
        snprintf(line[6], sizeof line[6], "YOUR SLOT     %ld", (long)g->client_num);
        if (live) snprintf(line[7], sizeof line[7], "RECEIVED      %u MESSAGES, %u COMMANDS", (unsigned)x4->messages, (unsigned)x4->commands);
        else snprintf(line[7], sizeof line[7], "NETFREQ.TBL IS MISSING: NO MESSAGES READ");
        if (g->pure) snprintf(line[9], sizeof line[9], "THIS SERVER HAS SV_PURE 1: CANNOT ENTER");
        else if (!can_play) snprintf(line[9], sizeof line[9], "NETFIELDS.TBL IS MISSING: CANNOT ENTER");
        snprintf(line[10], sizeof line[10], live ? "O LEAVES AND FREES YOUR SLOT" : "THE SERVER FREES YOUR SLOT BY ITSELF");
    } else if (x4->state == X4_LOADING) {
        snprintf(line[2], sizeof line[2], "COD4X: RECEIVING THE GAME STATE");
        snprintf(line[3], sizeof line[3], "%u KIB", (unsigned)(x4->bytes_in / 1024u));
        snprintf(line[4], sizeof line[4], "%.47s", x4->error);   /* a queue position, when the server is full */
    } else {
        snprintf(line[2], sizeof line[2], "COD4X: CONNECTING");
        snprintf(line[3], sizeof line[3], "%.47s", x4->error);
    }
    if (net_ready && (!started || conn->state != CONN_COD4X)) {   /* nothing from the server yet: where does it stop? */
        char diag[NET_DIAG_LINES][48];
        net_diag(diag);
        for (int i = 0; i < NET_DIAG_LINES; i++) snprintf(line[5 + i], sizeof line[0], "%.47s", diag[i]);
    }
    for (unsigned i = 0; i < MENU_JOIN_LINES; i++) menu_join_line(i, line[i]);
}

static ProfileMatch g_match;

/* Every server command of a CoD4x match: some carry experience and stats. */
static void x4_note_command(void *ctx, const char *text)
{
    (void)ctx;
    if (profile_command(&g_profile, &g_match, text)) g_profile_changed = 1;
}

static void net_log_cmd(const char *t, uint32_t len)
{
    if (len > 5 && memcmp(t, "stat ", 5) == 0) note_stat(t, len);
    static unsigned logged;
    if (logged < 400u) { logged++; printf("srvcmd: %.*s\n", (int)(len > 100u ? 100u : len), t); }
}

/* The server time the other players are drawn at: about one snapshot behind the newest, advancing evenly (ViewClock). Commands are stamped
 * with this same moment, as the PC client does: the server's lag compensation rewinds targets to a command's time when it judges a shot. */
static ViewClock g_clock;

static void note_snapshot(const Session *s, uint32_t now) { clock_snapshot(&g_clock, s->snap_time, s->snap_time - s->prev_snap_time, now); }

/* Vibration: until when each motor runs. A shot buzzes the small one, a hit or a knife swing thumps the big one. */
static uint32_t g_buzz_until, g_thump_until;
static void rumble(uint32_t now, uint32_t buzz_ms, uint32_t thump_ms)
{
    if (buzz_ms) g_buzz_until = now + buzz_ms;
    if (thump_ms) g_thump_until = now + thump_ms;
}

static void rumble_update(const Session *s, uint32_t now, int on)
{
    static uint32_t seen_damage;
    static int primed;
    if (!s->snaps_ok) primed = 0;
    else if (!primed) { primed = 1; seen_damage = s->damage_event; }
    else if (s->damage_event != seen_damage) {
        seen_damage = s->damage_event;
        if (s->damage_count) rumble(now, 0u, 260u);
    }
    const int buzz = on && (int32_t)(g_buzz_until - now) > 0, thump = on && (int32_t)(g_thump_until - now) > 0;
    pad_rumble(buzz, thump ? 200 : 0);
}

/* The hitmarker and a red marker at the screen edge on the side a hit came from. */
static void hits_draw(GSGLOBAL *gs, const Session *s, float view_yaw, uint32_t now)
{
    static uint32_t seen_damage, hit_at;
    static float hit_rel;
    static int hit_directed, primed;

    {   /* hitmarker: four short diagonals around the crosshair, fading as long as the server's damage script fades its own */
        static uint32_t seen_hits, mark_at;
        if (s->hit_seq != seen_hits) {
            mark_at = s->hit_seq > seen_hits ? (now ? now : 1u) : 0u;
            seen_hits = s->hit_seq;
        }
        const uint32_t life = s->hit_ms > 0 && s->hit_ms < 3000 ? (uint32_t)s->hit_ms : 1000u;
        if (mark_at && now - mark_at < life) {
            const float cx = (float)gs->Width * 0.5f, cy = (float)gs->Height * 0.5f;
            const u64 white = GS_SETREG_RGBAQ(0xF8, 0xF8, 0xF8, (int)(0x80u * (life - (now - mark_at)) / life), 0);
            gs->PrimAlphaEnable = GS_SETTING_ON;
            gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
            for (int i = 0; i < 6; i++) {
                const float d = 6.0f + 2.0f * (float)i;
                for (int q = 0; q < 4; q++) {
                    const float x = cx + (q & 1 ? d : -d), y = cy + (q & 2 ? d : -d);
                    gsKit_prim_sprite(gs, x - 1.0f, y - 1.0f, x + 1.0f, y + 1.0f, 0xFFFF, white);
                }
            }
            gs->PrimAlphaEnable = GS_SETTING_OFF;
        }
    }

    if (!s->snaps_ok) { primed = 0; return; }
    if (!primed) { primed = 1; seen_damage = s->damage_event; }
    if (s->damage_event != seen_damage) {
        seen_damage = s->damage_event;
        if (s->damage_count) {
            hit_at = now ? now : 1u;
            hit_directed = !(s->damage_yaw == 255u && s->damage_pitch == 255u);
            hit_rel = ((float)s->damage_yaw * (360.0f / 256.0f) + 180.0f - view_yaw) * 0.017453292f;   /* where it came from, relative to the view */
        }
    }
    if (!hit_at || now - hit_at > 900u || s->health <= 0) return;
    const int w = (int)gs->Width, h = (int)gs->Height;
    const int alpha = (int)(0x60u * (900u - (now - hit_at)) / 900u);
    const u64 red = GS_SETREG_RGBAQ(0xC0, 0x08, 0x08, alpha, 0);
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gsKit_set_primalpha(gs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
    if (hit_directed) {   /* a block on an ellipse around the crosshair: up is ahead, left is left */
        const float x = (float)w * 0.5f - sinf(hit_rel) * (float)w * 0.3f, y = (float)h * 0.5f - cosf(hit_rel) * (float)h * 0.3f;
        gsKit_prim_sprite(gs, x - 14.0f, y - 14.0f, x + 14.0f, y + 14.0f, 0xFFFF, red);
    } else {              /* no direction (a fall, a blast under the feet): the top and bottom edges */
        gsKit_prim_sprite(gs, 0.0f, 0.0f, (float)w, 20.0f, 0xFFFF, red);
        gsKit_prim_sprite(gs, 0.0f, (float)h - 20.0f, (float)w, (float)h, 0xFFFF, red);
    }
    gs->PrimAlphaEnable = GS_SETTING_OFF;
}

#define CORPSE_GUN_RANGE 150.0f      /* a dropped weapon this close (world units) keeps its body drawn */
int main(int argc, char **argv)
{
    printf("COD4PS2 %s boot (built %s %s)\n", COD4PS2_VERSION, __DATE__, __TIME__);

    fs_init(argc > 0 ? argv[0] : NULL);
    if (!mem_boot())
        halt("memory arenas could not be created");
    const char *storage_error = storage_init(argc > 0 ? argv[0] : NULL);
    if (storage_error)
        halt(storage_error);

    GSGLOBAL *gs = gfx_init();
    vu1_init();
    int pad_ok = pad_init(storage_has_pad_modules());
    printf("pad: init %s\n", pad_ok ? "ok" : "FAILED");

    char local_server[32] = "";
    /* Network: modules + DHCP start here; the server address comes from the optional file cod4ps2/server.txt ("a.b.c.d[:port]"). */
    {
        /* cod4ps2/server.txt: line 1 "a.b.c.d[:port]" server; optional line 2 "ip mask gateway" for a static address (otherwise DHCP). */
        Arena *perm = mem_arena(ARENA_PERM);
        size_t mark = arena_mark(perm);
        void *txt = NULL;
        long n = fs_read_file("cod4ps2/server.txt", perm, &txt);
        if (n > 0 && txt) {
            const char *t = (const char *)txt;
            size_t k = 0;
            while (k + 1 < sizeof local_server && (t[k] == '.' || t[k] == ':' || (t[k] >= '0' && t[k] <= '9'))) { local_server[k] = t[k]; k++; }
            local_server[k] = 0;
            const char *l2 = strchr(t, 10);
            char ip[32], mask[32], gw[32];
            if (l2 && sscanf(l2 + 1, "%31s %31s %31s", ip, mask, gw) == 3 && net_set_static(ip, mask, gw)) printf("net: static address from server.txt\n");
        }
        arena_reset_to(perm, mark);
    }
    {   /* cod4ps2/weapons.tbl (cod4ps2-convert weapons): weapon index -> clip and ammo type, as the server numbers them */
        Arena *perm = mem_arena(ARENA_PERM);
        size_t mark = arena_mark(perm);
        void *wt = NULL;
        long wn = fs_read_file("cod4ps2/weapons.tbl", perm, &wt);
        if (wn >= 6 && wt && memcmp(wt, "WTB5", 4) == 0) {
            const uint8_t *b = (const uint8_t *)wt;
            unsigned cnt = b[4] | (b[5] << 8);
            if (cnt > 255) cnt = 255;
            if ((long)(6 + cnt * 14) <= wn) {
                for (unsigned i = 0; i < cnt; i++) {
                    const uint8_t *r = b + 6 + i * 14;
                    g_wt_clip[i + 1] = r[0]; g_wt_ammo[i + 1] = r[1]; g_wt_prim[i + 1] = r[2]; g_wt_move[i + 1] = r[3]; g_wt_ads[i + 1] = r[4];
                    g_wt_kind[i + 1] = r[12]; g_wt_alt[i + 1] = r[13];
                    g_wt_fov[i + 1] = r[5]; g_wt_zin[i + 1] = r[6]; g_wt_zout[i + 1] = r[7];
                    g_wt_tin[i + 1] = (uint16_t)(r[8] | (r[9] << 8)); g_wt_tout[i + 1] = (uint16_t)(r[10] | (r[11] << 8));
                }
                g_wt_ok = 1;
                printf("weapons.tbl: %u weapons\n", cnt);
            }
        }
        arena_reset_to(perm, mark);
    }
    {   /* cod4ps2/wfeel.tbl (cod4ps2-convert weapons): the scope's sway and the bob, per weapon. Without it the view stays still. */
        Arena *perm = mem_arena(ARENA_PERM);
        size_t mark = arena_mark(perm);
        void *wf = NULL;
        g_feel = (WeapFeel *)arena_alloc(perm, 255u * sizeof(WeapFeel), 8u);
        mark = arena_mark(perm);   /* the table stays; the file is read after it and let go */
        const long wn = fs_read_file("cod4ps2/wfeel.tbl", perm, &wf);
        if (wn > 0 && wf && g_feel) {
            g_feel_n = feel_load((const uint8_t *)wf, (size_t)wn, g_feel, 255u);
            printf("wfeel.tbl: %u weapons\n", g_feel_n);
        }
        arena_reset_to(perm, mark);
        feel_reset(&g_feel_st);
    }
    {   /* cod4ps2/wkick.tbl (cod4ps2-convert weapons): the recoil, per weapon. Without it the old generic kick is used. */
        Arena *perm = mem_arena(ARENA_PERM);
        size_t mark = arena_mark(perm);
        void *wk = NULL;
        g_kk = (WeapKick *)arena_alloc(perm, 255u * sizeof(WeapKick), 8u);
        mark = arena_mark(perm);
        const long kn = fs_read_file("cod4ps2/wkick.tbl", perm, &wk);
        if (kn > 0 && wk && g_kk) {
            g_kk_n = kick_load((const uint8_t *)wk, (size_t)kn, g_kk, 255u);
            printf("wkick.tbl: %u weapons\n", g_kk_n);
        }
        arena_reset_to(perm, mark);
        kick_reset(&g_kick_st);
    }
    NetAddr4 join_to = { { 0 }, 0 };   /* the server being joined, as the join screen names it */
    static Huff huff;
    int huff_ok = 0;
    static uint8_t x4_table[X4_FIELDS_BYTES];   /* CoD4x: the match */
    static X4Fields x4_fields;
    static char x4_names[3072];
    static X4Game x4_game;
    int x4_fields_ok = 0;
    size_t x4_names_len = 0;
    profile_defaults(&g_profile);
    {   /* cod4ps2/ui.hud (cod4ps2-convert hud): the original HUD art, fonts and rank tables; stays in memory */
        char path[160];
        snprintf(path, sizeof path, "%scod4ps2/ui.hud", fs_root());
        art_load(path, mem_arena(ARENA_PERM));
    }
    {
        Arena *perm = mem_arena(ARENA_PERM);
        const size_t mark = arena_mark(perm);
        void *data = NULL;
        long len = fs_read_file("cod4ps2/profile.txt", perm, &data);
        if (len > 0) profile_parse(&g_profile, (const char *)data, (size_t)len);
        arena_reset_to(perm, mark);
        data = NULL;
        len = fs_read_file("cod4ps2/classes.tbl", perm, &data);
        menu_init(&g_profile, len > 0 ? (const char *)data : NULL, len > 0 ? (size_t)len : 0u, local_server);
        arena_reset_to(perm, mark);
        data = NULL;
        len = fs_read_file("cod4ps2/servers.txt", perm, &data);   /* the servers joined before */
        browser_load(len > 0 ? (const char *)data : NULL, len > 0 ? (size_t)len : 0u);
        arena_reset_to(perm, mark);
        data = NULL;   /* the compression table of CoD4x messages (cod4ps2-convert netfreq) */
        len = fs_read_file("cod4ps2/netfreq.tbl", perm, &data);
        huff_ok = len == (long)HUFF_TABLE_BYTES && huff_build(&huff, (const uint8_t *)data);
        if (!huff_ok) printf("cod4x: no netfreq.tbl: a CoD4x join stops at the game state\n");
        arena_reset_to(perm, mark);
        data = NULL;   /* the snapshot field tables (cod4ps2-convert netfields) and our weapon names (... weapons) */
        len = fs_read_file("cod4ps2/netfields.tbl", perm, &data);
        if (len > 0 && len <= (long)sizeof x4_table) {
            memcpy(x4_table, data, (size_t)len);
            x4_fields_ok = x4_fields_load(&x4_fields, x4_table, (size_t)len);
        }
        if (!x4_fields_ok) printf("cod4x: no netfields.tbl: a CoD4x match cannot be entered\n");
        arena_reset_to(perm, mark);
        data = NULL;
        len = fs_read_file("cod4ps2/weapons.nam", perm, &data);
        if (len > 0 && len <= (long)sizeof x4_names) {
            memcpy(x4_names, data, (size_t)len);
            x4_names_len = (size_t)len;
            hud_set_weapons(x4_names, x4_names_len);
        }
        arena_reset_to(perm, mark);
        data = NULL;
#ifdef COD4PS2_DEV
        if (fs_read_file("cod4ps2/autojoin.txt", perm, &data) >= 0 && local_server[0]) {
            g_dev_autoclass = 1;   /* and spawns with the class in profile.txt, with no one at the pad */
            if (net_set_server(local_server)) printf("net: joining server.txt (autojoin)\n");
            master_parse_addresses(local_server, strlen(local_server), &join_to, 1);
        } else
#endif
            menu_open_main();
        arena_reset_to(perm, mark);
    }
    net_start();
    loader_start();
    if (!audio_start(mem_arena(ARENA_PERM)))   /* after net_start: it enables loading modules from memory */
        printf("audio: off\n");
    audio_set_level(g_profile.volume);
    static uint8_t conn_frag[NC_MAX_MESSAGE];
    static uint8_t conn_msg[32768] __attribute__((aligned(4)));
    static Conn conn;
    conn_init(&conn, conn_frag, sizeof conn_frag, (uint16_t)(ee_cycles() & 0xffffu), g_profile.name);
    static Cod4x x4;   /* takes over from conn when the server is CoD4x */
    /* One value for the whole run: a CoD4x server gives the same slot back to the same address and qport. */
    const uint16_t x4_qport = (uint16_t)((ee_cycles() >> 3) ^ 0x4a4du);
    static Session sess;
    session_init(&sess, 0);
    sess.on_cmd = net_log_cmd;
    uint32_t net_ms = 0, last_cl_send = 0, snap_rx_ms = 0, last_snaps = 0;
    int sent_join = 0; g_uploading = 0;
    uint32_t last_menu_seq = 0, last_map_seq = 0;
    int conn_started = 0;
    float aim_yaw = 0.0f, aim_pitch = 0.0f;   /* degrees: the client's own view, steered by the right stick */
    int aim_init = 0;

    /* Filesystem smoke test: game.ini is optional at this stage. */
    {
        Arena *perm = mem_arena(ARENA_PERM);
        size_t mark = arena_mark(perm);
        void *ini = NULL;
        fs_read_file("cod4ps2/game.ini", perm, &ini);
        printf("fs: %s\n", fs_last_status());
        arena_reset_to(perm, mark);
    }

    if (!scene_init(gs, mem_arena(ARENA_MAP), mem_arena(ARENA_TEX)))
        halt("scene init failed (arena exhausted)");

    if (!viewmodel_init(gs, mem_arena(ARENA_PERM)))
        printf("viewmodel: no memory, the weapon is not drawn\n");
    if (!players_init(gs, mem_arena(ARENA_PERM)))
        printf("players: no memory, other players are markers\n");

    Camera cam;
    scene_camera_init(&cam);

    OverlayStats os;
    memset(&os, 0, sizeof os);
    snprintf(os.world_line, sizeof os.world_line, "WORLD NOT LOADED");
    snprintf(os.golden_line, sizeof os.golden_line, "NO GOLDEN CHECK");
    Clp clp;
    int clp_ok = 0;
    snprintf(os.render_line, sizeof os.render_line, "RENDER NOT LOADED");
#ifdef COD4PS2_DEV   /* development harness: not in a release build */
    {   /* cod4ps2/map.txt: the level to load (a name such as mp_crash) */
        Arena *perm = mem_arena(ARENA_PERM);
        size_t mark = arena_mark(perm);
        void *mt = NULL;
        long mn = fs_read_file("cod4ps2/map.txt", perm, &mt);
        if (mn > 0 && mt) {
            char nm[40];
            if (sscanf((const char *)mt, "%39[A-Za-z0-9_]", nm) == 1) { snprintf(g_map, sizeof g_map, "%s", nm); printf("map: %s from map.txt\n", g_map); }
        }
        arena_reset_to(perm, mark);
    }
#endif
    players_set_vu0(1);   /* the body vertices on VU0 */
    g_tg_body = 1;
    g_tg_clip = 0;        /* the VU0 clip transform stays off: it is not bit for bit the FPU's and was never timed on a console */
    load_world(&os, &clp, &clp_ok);
    scene_set_strips(g_profile.fix_strips);
    os.world_mode = clp_ok ? load_render(gs, &os, &clp) : 0;
    g_world_loaded = clp_ok && os.world_mode;
    players_load(gs, g_map);
    os.video_pal = gs->Mode == GS_MODE_PAL;
    os.width = gs->Width;
    os.height = gs->Height;

    float ring[TIMING_WINDOW] = {0};
    unsigned ring_n = 0, ring_i = 0;
    uint32_t last = ee_cycles();
    float accum = 0.0f;
    if (g_profile.overlay == 3) g_profile.overlay = 2;   /* never start a session with the picture cut off */
    int show_overlay = g_profile.overlay;
    shot_init(mem_arena(ARENA_PERM));
    bench_init(mem_arena(ARENA_PERM), shot_active(), g_map);
    if (shot_active()) { show_overlay = 0; menu_close(); }
    FramePace pace = {0};
    const uint32_t field_cycles = gs->Mode == GS_MODE_PAL ? 5898240u : 4920115u;
    OverlayStats os_shown = os;
    PadState pad;
    SceneStats ss;
    memset(&ss, 0, sizeof ss);

    for (;;) {
        uint32_t now = ee_cycles();
        float dt = (float)(uint32_t)(now - last) / (float)EE_HZ;
        perf_add(PERF_FRAME, now - last);
        perf_frame_end();
        last = now;
        const float frame_ms = dt * 1000.0f;   /* before the clamp: the readout for slow frames wants the truth */
        if (dt > 0.25f)
            dt = 0.25f;   /* a stall (load, breakpoint) must not trigger a spiral of catch-up ticks */

        ring[ring_i] = dt * 1000.0f;
        ring_i = (ring_i + 1) % TIMING_WINDOW;
        if (ring_n < TIMING_WINDOW)
            ring_n++;
        float sum = 0, mx = 0;
        for (unsigned i = 0; i < ring_n; i++) {
            sum += ring[i];
            if (ring[i] > mx) mx = ring[i];
        }
        os.ms_avg = sum / (float)ring_n;
        os.ms_max = mx;
        os.fps = os.ms_avg > 0.0f ? 1000.0f / os.ms_avg : 0.0f;

        /* Input is polled once per rendered frame; simulation steps at a fixed rate. */
        pad_poll(&pad);
        {
            static unsigned upload_again;
            if ((pad.pressed & PB_START) && !menu_active() && conn_started) { menu_open_pause(); pad.pressed = 0; }
            if (menu_active()) {
                const MenuResult mr = menu_input(&pad, net_state() == NET_READY);
                if (mr.action == MENU_CONNECT) {
                    char to[32];
                    snprintf(to, sizeof to, "%u.%u.%u.%u:%u", mr.to.ip[0], mr.to.ip[1], mr.to.ip[2], mr.to.ip[3], mr.to.port);
                    if (net_set_server(to)) {
                        join_to = mr.to;
                        conn.state = CONN_IDLE;
                        memset(&x4, 0, sizeof x4);
                        conn_started = 0; sent_join = 0; g_uploading = 0; last_menu_seq = 0; last_map_seq = 0; last_snaps = 0; aim_init = 0;
                        predict_reset(&g_pred);
                        printf("menu: joining %s\n", to);
                    }
                } else if (mr.action == MENU_LEAVE) {
                    if (conn_started && conn.state == CONN_CONNECTED) {
                        uint8_t bye[512];
                        session_command(&sess, "disconnect");
                        const uint32_t n = session_build(&sess, bye, sizeof bye);
                        if (n) conn_send_message(&conn, bye, n, net_send, NULL);
                    }
                    if (x4.state == X4_LIVE) printf("cod4x: leaving after %u messages, %u commands, %u not understood\n", (unsigned)x4.messages, (unsigned)x4.commands, (unsigned)x4.unread);
                    x4_disconnect(&x4, net_send, NULL);   /* frees a CoD4x slot at once; before the net forgets the server */
                    memset(&x4, 0, sizeof x4);
                    if (g_profile_changed) profile_save();   /* what the match earned */
                    net_clear_server();
                    session_init(&sess, conn.qport);
                    conn.state = CONN_IDLE;
                    conn_started = 0;
                    printf("menu: left the server\n");
                } else if (mr.action == MENU_CLASS && conn_started && sess.have_server_id) {
                    char cmd[SESSION_CMD_MAX];
                    snprintf(cmd, sizeof cmd, "mr %d changeclass %s", sess.server_id, profile_class_response(&g_profile));
                    session_command(&sess, cmd);
                } else if (mr.action == MENU_TEAM && conn_started && sess.have_server_id) {
                    char cmd[SESSION_CMD_MAX];
                    snprintf(cmd, sizeof cmd, "mr %d team_marinesopfor %s", sess.server_id, mr.team);
                    session_command(&sess, cmd);
                }
                if (menu_take_dirty()) {
                    g_profile_changed = 1;
                    upload_again = 1;
                    show_overlay = g_profile.overlay;
                    audio_set_level(g_profile.volume);
                    snprintf(conn.name, sizeof conn.name, "%s", g_profile.name);   /* used by the next join */
                }
                if (!menu_active() || menu_at_root() || mr.action != MENU_NOTHING) {   /* backing out or closing: write, and tell the server the new setups */
                    if (g_profile_changed) profile_save();
                    if (upload_again && conn_started && sent_join) g_upload_at = 0;
                    upload_again = 0;
                }
                pad.down = pad.pressed = 0;
                pad.lx = pad.ly = pad.rx = pad.ry = 0.0f;
            }
        }
        if (show_overlay >= 2 && (pad.down & PB_SELECT) && (pad.pressed & PB_UP)) {   /* SELECT+UP: cluster culling on/off */
            vu1w_set_cluster_cull(!vu1w_cluster_cull());
            pad.pressed = (uint16_t)(pad.pressed & ~PB_UP);
            printf("test: cluster culling %d\n", vu1w_cluster_cull());
        }
        if (show_overlay >= 2 && (pad.down & PB_SELECT) && (pad.pressed & (PB_LEFT | PB_RIGHT))) {   /* test toggles, only while a timing overlay is up */
            if (pad.pressed & PB_LEFT) { g_tg_body ^= 1; players_set_vu0(g_tg_body); }
            if (pad.pressed & PB_RIGHT) { g_tg_clip ^= 1; scene_set_clip_vu0(g_tg_clip); }
            pad.pressed = (uint16_t)(pad.pressed & ~(PB_LEFT | PB_RIGHT));
            printf("test: body VU0 %d, clip VU0 %d%s", g_tg_body, g_tg_clip, "\n");
        }
        perf_set_options(g_tg_body, g_tg_clip, vu1w_cluster_cull(), g_trace_stagger, !g_profile.players_detailed, scene_pressure() > 0.5f);
        {   /* the player's control settings: from here on the pad says what the game is to do */
            static ControlState controls;
            controls_apply(&controls, &g_profile, &pad, conn_started && !menu_active() && sess.health > 0,
                           g_aim > 0.9f && g_aim_fov < 40.0f, (sess.pm_flags & (1u << 15)) != 0);
        }
        if (pad.pressed & PB_TRIANGLE) g_sw_req = 1;   /* latched: the usercmd rate is lower than the frame rate */
        g_tapped |= pad.pressed & (PB_R1 | PB_R2 | PB_R3 | PB_L1);
        if (pad.pressed & PB_UP) g_slot_req = 1;       /* console action slots: up, down, left, right */
        if (pad.pressed & PB_DOWN) g_slot_req = 2;
        if (pad.pressed & PB_LEFT) g_slot_req = 3;
        if (pad.pressed & PB_RIGHT) g_slot_req = 4;
        {   /* console stance: tap circle toggles crouch, hold it to go prone; cross or sprint stands up */
            static uint32_t circle_ms;
            static uint16_t was_down;
            static int held_long;
            if (pad.pressed & PB_CIRCLE) { circle_ms = net_ms; held_long = 0; }
            if ((pad.down & PB_CIRCLE) && !held_long && net_ms - circle_ms >= 400u) { g_stance = 2; held_long = 1; }
            if ((was_down & PB_CIRCLE) && !(pad.down & PB_CIRCLE) && !held_long) g_stance = g_stance == 1 ? 0 : 1;
            if ((pad.pressed & PB_CROSS) && g_stance) { g_stance = 0; g_jump_block = 1; }
            if (!(pad.down & PB_CROSS)) g_jump_block = 0;
            if (pad.pressed & PB_L3) g_stance = 0;
            if (sess.health <= 0) g_stance = 0;
            was_down = pad.down;
        }
        {   /* whole milliseconds, carrying the rest: dropping it each frame ran this clock 4% slow at 60 frames a second */
            static float rest;
            rest += dt * 1000.0f;
            const uint32_t whole = (uint32_t)rest;
            rest -= (float)whole;
            net_ms += whole;
        }
        move_input(&pad, conn.state == CONN_COD4X);
        if (conn_started && (conn.state == CONN_CONNECTED || (conn.state == CONN_COD4X && (x4.state == X4_GAMESTATE || x4.state == X4_LIVE))))
            browser_remember(&join_to);   /* the server let us in */
        if (browser_take_changed()) servers_save();
        net_poll(net_ms);
        if (net_state() == NET_READY && net_has_server()) {
            if (!conn_started) { conn_started = 1; memset(&x4, 0, sizeof x4); conn.qport = (uint16_t)((ee_cycles() >> 4) ^ ee_cycles() << 7); session_init(&sess, conn.qport); sess.on_cmd = net_log_cmd; conn_begin(&conn, net_ms, net_send, NULL); }
            conn_update(&conn, net_ms, net_send, NULL);
            if (conn.state == CONN_FAILED) {   /* the server went away or refused us: start the join again every few seconds */
                static uint32_t failed_ms;
                if (!failed_ms) { failed_ms = net_ms | 1u; printf("net: %s; retrying\n", conn.error); }
                else if (net_ms - failed_ms >= 5000u) {
                    failed_ms = 0;
                    conn.qport = (uint16_t)((ee_cycles() >> 4) ^ ee_cycles() << 7);
                    session_init(&sess, conn.qport);
                    sess.on_cmd = net_log_cmd;
                    sent_join = 0; g_uploading = 0; last_menu_seq = 0; last_map_seq = 0; last_snaps = 0; aim_init = 0;
                    predict_reset(&g_pred);
                    conn_begin(&conn, net_ms, net_send, NULL);
                }
            }
#ifdef COD4PS2_DEV
            const uint32_t rx_start = ee_cycles();
#endif
            for (int k = 0; k < 16; k++) {   /* everything the receive thread has queued */
                static uint8_t pkt[1500];
                size_t len = net_recv(pkt, sizeof pkt);
                if (!len) break;
                uint32_t mlen = 0;
                if (conn.state == CONN_COD4X) {
                    x4_receive(&x4, net_ms, pkt, len, net_send, NULL);
                    if (sess.snaps_ok != last_snaps) { last_snaps = sess.snaps_ok; snap_rx_ms = net_ms; note_snapshot(&sess, net_ms); }
                    continue;
                }
                if (conn_receive(&conn, net_ms, pkt, len, conn_msg, sizeof conn_msg, &mlen, net_send, NULL) && conn.state == CONN_CONNECTED) {
                    session_on_message(&sess, conn_msg, mlen);
                    if (sess.snaps_ok != last_snaps) { last_snaps = sess.snaps_ok; snap_rx_ms = net_ms; note_snapshot(&sess, net_ms); }
                }
                if (conn.state == CONN_COD4X) {   /* the challenge answer was CoD4x's */
                    printf("cod4x: the server is CoD4x, connecting\n");
                    x4_begin(&x4, (int32_t)conn.challenge, x4_qport, conn.name, net_ms, net_send, NULL);
                    x4_enable(&x4, huff_ok ? &huff : NULL, conn_frag, sizeof conn_frag);   /* conn is idle: its buffer is free */
                    x4_stats(&x4, profile_stat, &g_profile);
                    x4.on_command = x4_note_command;
                    memset(&g_match, 0, sizeof g_match);
                    if (x4_fields_ok) {
                        x4_game_init(&x4_game, &x4_fields, &sess, (uint32_t *)(void *)conn_msg, sizeof conn_msg / 4u);   /* as free as conn_frag */
                        if (x4_names_len && g_wt_ok) x4_game_weapons(&x4_game, x4_names, x4_names_len, g_wt_clip, g_wt_ammo);
                        x4_play(&x4, &x4_game);
                    }
                    if (!menu_joining()) menu_open_join();   /* autojoin: there is no game view to fall back on */
                }
            }
#ifdef COD4PS2_DEV
            perf_add(PERF_RECEIVE, ee_cycles() - rx_start);
#endif
            if (conn.state == CONN_COD4X) {
                static X4State shown;
                x4_update(&x4, net_ms, net_send, NULL);
                {   /* how the match is arriving, now and then: 20 updates a second, nearly all deltas, is healthy */
                    static uint32_t from_ms, from_snaps, from_deltas, from_missed;
                    if (x4.state != X4_LIVE || sess.snaps_ok < from_snaps) { from_ms = net_ms; from_snaps = sess.snaps_ok; from_deltas = x4_game.deltas; from_missed = x4_game.delta_missed; }
                    else if (net_ms - from_ms >= 10000u) {
                        printf("cod4x: %u updates in %u ms, %u deltas, %u missed, %u messages not understood\n", (unsigned)(sess.snaps_ok - from_snaps), (unsigned)(net_ms - from_ms),
                               (unsigned)(x4_game.deltas - from_deltas), (unsigned)(x4_game.delta_missed - from_missed), (unsigned)x4.unread);
                        from_ms = net_ms; from_snaps = sess.snaps_ok; from_deltas = x4_game.deltas; from_missed = x4_game.delta_missed;
                    }
                }
                if (x4.state != shown) {
                    shown = x4.state;
                    if (shown == X4_LOADING) printf("cod4x: accepted, receiving the game state\n");
                    else if (shown == X4_FAILED) printf("cod4x: failed: %s\n", x4.error);
                    else if (shown == X4_GAMESTATE || shown == X4_LIVE)
                        printf("cod4x: baselines %u (%s, %u words), sv_pure %d\n", (unsigned)x4_game.baselines, x4.baselines_ok ? "read" : "NOT read", (unsigned)x4_game.base_len, x4.gs.pure),
                        printf("cod4x: game state in: host '%s' map '%s' mode '%s' maxclients %ld configstrings %u (%u used) client %ld serverid %ld, %u bytes\n",
                               x4.gs.hostname, x4.gs.map, x4.gs.gametype, (long)x4.gs.max_clients, (unsigned)x4.gs.configstrings, (unsigned)x4.gs.nonempty,
                               (long)x4.gs.client_num, (long)x4.gs.server_id, (unsigned)x4.bytes_in);
                }
            }
            if (conn.state == CONN_CONNECTED && sess.snaps_ok && sess.out_pending == 0u) {   /* one command at a time */
                char cmd[SESSION_CMD_MAX];
                if (!sent_join && !g_uploading) { g_uploading = 1; g_upload_at = 0; }
                if (profile_upload(&g_profile, &g_upload_at, cmd, sizeof cmd)) session_command(&sess, cmd);
                else if (!sent_join) {
                    sent_join = 1;
                    g_uploading = 0;
                    session_command(&sess, "statsdone");   /* the profile is complete: the server may begin the client */
                }
            }
            if (sess.map_seq != last_map_seq) {   /* a level change: the server restarts the join (stats, team menu, class menu) */
                if (last_map_seq != 0u) { sent_join = 0; g_uploading = 0; sess.snaps_ok = 0; sess.n_cmds = 0; aim_init = 0; predict_reset(&g_pred);printf("net: map change to %s\n", sess.map_name); }
                last_map_seq = sess.map_seq;
            }
            if (sess.menu_seq != last_menu_seq && sess.have_server_id) {   /* the server opened a menu: auto-assign the team, let the player pick the class */
                last_menu_seq = sess.menu_seq;
                if (strcmp(sess.open_menu, "team_marinesopfor") == 0) {
                    char mr[SESSION_CMD_MAX];
                    snprintf(mr, sizeof mr, "mr %d team_marinesopfor autoassign", sess.server_id);
                    session_command(&sess, mr);
                    printf("net: team menu answered (server id %d)\n", sess.server_id);
                } else if (strcmp(sess.open_menu, "changeclass_marines") == 0 || strcmp(sess.open_menu, "changeclass_opfor") == 0) {
#ifdef COD4PS2_DEV
                    if (g_dev_autoclass) {
                        char cmd[SESSION_CMD_MAX];
                        snprintf(cmd, sizeof cmd, "mr %d changeclass %s", sess.server_id, profile_class_response(&g_profile));
                        session_command(&sess, cmd);
                    } else
#endif
                    menu_open_class();   /* MENU_CLASS answers it */
                    printf("net: choose a class (%s)\n", sess.open_menu);
                }
            }
            const int on_x4 = conn.state == CONN_COD4X && x4.state == X4_LIVE;
            /* CoD4x: a command each frame, as the PC client sends them; else the server's snapshot rate, also the keep-alive */
            if ((conn.state == CONN_CONNECTED || on_x4) && net_ms - last_cl_send >= (on_x4 ? 15u : 50u)) {
                uint8_t cmsg[512];
                if (sess.snaps_ok) {   /* usercmd: the server's own view angles (the pad does not steer the view yet) and the left stick as movement */
                    UserCmd uc;
                    memset(&uc, 0, sizeof uc);
                    {
                        static int32_t last_time;   /* command times must only go forward, except when the server's clock restarts */
                        const int32_t t = clock_time(&g_clock, net_ms);
                        uc.server_time = t > last_time || last_time - t > 1000 ? t : last_time + 1;
                        last_time = uc.server_time;
                    }
                    if (!aim_init) { aim_init = 1; aim_pitch = sess.viewangles[0]; aim_yaw = sess.viewangles[1]; }
                    {
                        const float ang[3] = { aim_pitch - sess.delta_angles[0], aim_yaw - sess.delta_angles[1], 0.0f - sess.delta_angles[2] };
                        for (int a = 0; a < 3; a++) uc.angles[a] = (int32_t)(ang[a] * (65536.0f / 360.0f)) & 0xffff;
                    }
                    uc.forwardmove = g_move_forward;
                    uc.rightmove = g_move_right;
                    /* The command must always name a weapon: when the server takes the held one away (a pickup swaps it) and this
                     * client answered "none", the player stayed empty-handed, unable to fire or switch. */
                    static uint32_t last_held, ask_seen;
                    if (sess.health <= 0) last_held = 0;
                    else if (sess.ps_weapon) last_held = sess.ps_weapon;
                    const uint32_t held = sess.ps_weapon ? sess.ps_weapon : sess.health > 0 ? x4_weapon_fallback(&sess, last_held, g_wt_prim) : 0u;
                    if (sess.weapon_ask_seq != ask_seen) {
                        ask_seen = sess.weapon_ask_seq;
                        if (sess.weapon_asked) { g_sw_to = sess.weapon_asked; g_sw_until = net_ms + 3000u; printf("weapon: server asks for %u\n", (unsigned)g_sw_to); }
                    }
                    if (g_sw_req) {   /* triangle: ask for the next owned primary weapon (the server honours usercmd.weapon when no script choice is pending) */
                        g_sw_req = 0;
                        for (uint32_t k = 1; k < 255u && held; k++) {
                            const uint32_t w = ((held & 255u) + k - 1u) % 255u + 1u;
                            if (w == held || !((sess.inv_owned[w >> 5] >> (w & 31u)) & 1u) || !g_wt_prim[w]) continue;
                            g_sw_to = w; g_sw_until = net_ms + 2000u; printf("weapon: switch %u -> %u\n", (unsigned)held, (unsigned)w);
                            break;
                        }
                    }
                    uint32_t slot_buttons = 0;
                    if (g_slot_req) {   /* d-pad: equipment, launcher, night vision, as the server set the slots */
                        const int k = g_slot_req - 1;
                        static uint32_t before_slot;
                        uint32_t to = 0;
                        if (sess.slot_type[k] == 1) {
                            to = sess.slot_param[k];
                            if (to == held) to = before_slot;   /* pressed again: put it away */
                            else if (to && to < 256u && ((sess.inv_owned[to >> 5] >> (to & 31u)) & 1u)) { if (held && held < 256u && g_wt_prim[held]) before_slot = held; }
                            else to = 0;
                        } else if (sess.slot_type[k] == 2 && held < 256u) to = g_wt_alt[held];
                        else if (sess.slot_type[k] == 3) slot_buttons = 1u << 18;
                        if (to) { g_sw_to = to; g_sw_until = net_ms + 2000u; printf("weapon: slot %d -> %u\n", k + 1, (unsigned)to); }
                        g_slot_req = 0;
                    }
                    if (g_sw_to && (sess.ps_weapon == g_sw_to || (int32_t)(net_ms - g_sw_until) > 0)) g_sw_to = 0;
                    uc.weapon = (uint16_t)(g_sw_to ? g_sw_to : held);   /* a zero asks for none */
                    {   /* CoD4 button bits (sim pm button::*): R2 fire, L2 aim down sights, R1 frag, L1 special grenade, cross jump, circle crouch, square reload, R3 melee, L3 sprint */
                        const uint32_t d = pad.down | g_tapped;
                        g_tapped = 0;
                        uint32_t b = slot_buttons;
                        if (d & PB_R2) b |= 1u << 0;
                        if (d & PB_R1) b |= 1u << 14;   /* the server runs the throw: held cooks, released throws */
                        if (d & PB_L1) b |= 1u << 15;
                        if (d & PB_L3) b |= 1u << 1;
                        if (d & PB_R3) {   /* melee on R3, as on the console (triangle switches weapons) */
                            b |= 1u << 2;
                            session_melee_target(&sess, aim_yaw, &uc.melee_charge_yaw, &uc.melee_charge_dist);
                        }
                        if (d & PB_SQUARE) b |= 1u << 4 | 1u << 5;   /* reload, and the console's use-or-reload: plant, defuse */
                        if (g_stance == 1) b |= 1u << 9;
                        if (g_stance == 2) b |= 1u << 8;
                        if ((d & PB_CROSS) && !g_jump_block) b |= 1u << 10;
                        if (d & PB_L2) b |= 1u << 11;
                        if ((d & PB_L3) && g_aim > 0.9f && g_aim_fov < 40.0f) b |= 1u << 13;   /* scoped: L3 holds the breath */
                        uc.buttons = b;
                    }
                    session_push_cmd(&sess, &uc);
                    {
                        const PmCmd sent = move_cmd(&pad, &sess, aim_yaw, uc.server_time);
                        predict_sent(&g_pred, &sent);
                    }
                }
                if (!on_x4) {
                    uint32_t cl = session_build(&sess, cmsg, sizeof cmsg);
                    if (cl) conn_send_message(&conn, cmsg, cl, net_send, NULL);
                } else x4_update(&x4, net_ms, net_send, NULL);   /* the new command and what is waiting for the server, now */
                last_cl_send = net_ms;
            }
        }
        {
            static const char *const cs[] = { "IDLE", "CHALLENGING", "CONNECTING", "CONNECTED", "FAILED", "COD4X" };
            if (conn.state == CONN_COD4X) sess.messages = x4.messages;
            if (conn_started) snprintf(os.net_line, sizeof os.net_line, "%.34s | %s MSG %u CMD %u", net_status(), cs[conn.state], (unsigned)sess.messages, (unsigned)sess.cmds_taken);
            else snprintf(os.net_line, sizeof os.net_line, "%.60s", net_status());
            if (sess.cmds_taken) snprintf(os.cmd_line, sizeof os.cmd_line, "SRV %.60s", sess.last_cmd);
            if (sess.snaps_ok) snprintf(os.snap_line, sizeof os.snap_line, "SNAP %u OK %u BAD %u HP %d POS %.0f %.0f %.0f EYE %.0f", (unsigned)sess.snap_num, (unsigned)sess.snaps_ok, (unsigned)sess.snaps_bad, (int)sess.health, (double)sess.origin[0], (double)sess.origin[1], (double)sess.origin[2], (double)sess.view_height);
            if (sess.snaps_ok) {
                unsigned np = 0; for (uint32_t q = 0; q < sess.n_ents; q++) if (sess.ents[q].etype == 1) np++;
                snprintf(os.ent_line, sizeof os.ent_line, "ENT %u PL %u HUD %u OBJ %u OK %u/%u BAD %u/%u", (unsigned)sess.ents_total, np, (unsigned)sess.hud_count, (unsigned)sess.obj_active, (unsigned)sess.ents_ok, (unsigned)sess.ui_ok, (unsigned)sess.ents_bad, (unsigned)sess.ui_bad);
            }
        }

        accum += dt;
        int steps = 0;
        /* in a game: a server of this client's own protocol, or a CoD4x match that has sent a snapshot */
        const int in_game = conn_started && (conn.state == CONN_CONNECTED || (conn.state == CONN_COD4X && x4.state == X4_LIVE && sess.snaps_ok));
        const int net_drive = in_game && sess.snaps_ok && sess.health > 0;
        {
            static uint32_t seen_shock;
            if (sess.shock_seq != seen_shock) {
                seen_shock = sess.shock_seq;
                g_shock_kind = sess.shock_kind; g_shock_ms = (uint32_t)sess.shock_ms; g_shock_from = net_ms;
                printf("shellshock: kind %u for %u ms\n", g_shock_kind, (unsigned)g_shock_ms);
            }
            if (sess.health <= 0) g_shock_kind = 0;
        }
        if (net_drive) {   /* the server owns the position; the client predicts it ahead of the next snapshot */
            if (aim_init) {   /* the view turns every frame, not only when a command is sent */
                /* zoomed views turn proportionally slower, so a scope can still be placed on a target */
                float turn = tanf(g_aim_fov * 0.0087266463f) / tanf(65.0f * 0.0087266463f);
                if (g_shock_kind == 2 && shock_left(net_ms)) turn *= 0.35f;   /* concussed: the view drags */
                turn *= 1.0f + (0.4f + 0.12f * (float)g_profile.sensitivity_ads - 1.0f) * g_aim;   /* settings: 5 is the stock rate */
                aim_yaw -= pad.rx * 180.0f * turn * (0.4f + 0.12f * (float)g_profile.sensitivity) * dt;
                aim_pitch += pad.ry * (g_profile.invert ? -120.0f : 120.0f) * turn * (0.4f + 0.12f * (float)g_profile.sensitivity_v) * dt;
                if (aim_pitch > 80.0f) aim_pitch = 80.0f;
                if (aim_pitch < -80.0f) aim_pitch = -80.0f;
            }
            float at[3] = { sess.origin[0], sess.origin[1], sess.origin[2] };
            float eye = sess.view_height > 10.0f && sess.view_height < 100.0f ? sess.view_height : 60.0f;
            static float eye_now = 60.0f;
            if (aim_init && clp_ok && g_world_loaded && (!sess.map_name[0] || strcmp(sess.map_name, g_map) == 0) && can_predict(&sess)) {
                PmState server, guess;
                server_move_state(&sess, &server);
                const PmCmd live = move_cmd(&pad, &sess, aim_yaw, clock_time(&g_clock, net_ms));
                const uint32_t t0 = ee_cycles();
#ifdef COD4PS2_DEV
                const uint32_t predict_start = ee_cycles();
#endif
                predict_run(&g_pred, &clp, &server, &live, &guess);
#ifdef COD4PS2_DEV
                perf_add(PERF_PREDICT, ee_cycles() - predict_start);
#endif
                memcpy(at, guess.origin, sizeof at);
                eye = pm_stand_eye(&guess);
                {
                    static float worst, worst_ms, sum_ms;
                    static unsigned frames, big;
                    const float ms = ms_since(t0);
                    if (g_pred.correction > worst) worst = g_pred.correction;
                    if (g_pred.correction > 8.0f) big++;
                    if (ms > worst_ms) worst_ms = ms;
                    sum_ms += ms;
                    if (++frames % 300u == 0u) {
                        printf("predict: worst correction %.1f in, %u frames over 8 in, average %.2f and worst %.2f ms EE, %d ms ahead\n", (double)worst, big, (double)(sum_ms / 300.0f), (double)worst_ms, (int)(live.server_time - server.command_time));
                        worst = worst_ms = sum_ms = 0.0f;
                        big = 0;
                    }
                    g_pred.correction = 0.0f;
                }
            } else predict_reset(&g_pred);
            eye_now += (eye - eye_now) * (dt * 12.0f < 1.0f ? dt * 12.0f : 1.0f);   /* stance changes ease */
            cam.x = at[0] * 0.0254f; cam.y = (at[2] + eye_now) * 0.0254f; cam.z = at[1] * 0.0254f;
            float sway[3] = { 0.0f, 0.0f, 0.0f };   /* the scope's idle sway, as the original game moves the view */
            {
                static uint32_t last_snap;
                static uint8_t last_cycle;
                static float cycle_rate, cycle_base, cycle_age;
                static int moved;
                cycle_age += dt;
                if (sess.snap_num != last_snap) {   /* the step phase arrives with the snapshots: carry it on between them */
                    const unsigned step = (unsigned)(uint8_t)(sess.bob_cycle - last_cycle);
                    const float gap = cycle_age > 0.02f ? cycle_age : 0.02f;
                    cycle_rate = step < 128u ? (float)step * (6.2831853f / 255.0f) / gap : 0.0f;
                    cycle_base = (float)sess.bob_cycle * (6.2831853f / 255.0f);
                    cycle_age = 0.0f;
                    last_cycle = sess.bob_cycle;
                    last_snap = sess.snap_num;
                    moved = 1;
                }
                {   /* the server starts its sway clock at the spawn: start ours there too, so that the two keep step */
                    static int was_alive;
                    const int alive = sess.health > 0;
                    if (alive && !was_alive) { feel_reset(&g_feel_st); kick_reset(&g_kick_st); }
                    was_alive = alive;
                }
                if (g_feel_n && sess.feel_ok && sess.health > 0 && !sess.follow && moved) {
                    FeelIn fi;
                    memset(&fi, 0, sizeof fi);
                    const unsigned w = sess.ps_weapon;
                    fi.w = w >= 1u && w <= g_feel_n ? &g_feel[w - 1u] : NULL;
                    fi.ads = g_aim;
                    fi.hold_breath = sess.hold_breath;
                    fi.speed = 0.0f;   /* no walking bob: only the idle sway of the scope is used */
                    fi.prone = (sess.pm_flags & 1u) != 0;
                    fi.crouch = !fi.prone && (sess.pm_flags & 2u) != 0;
                    fi.sprint = (sess.pm_flags & (1u << 15)) != 0;
                    fi.dt = dt;
                    fi.bob_phase = cycle_base + 6.2831853f + cycle_rate * (cycle_age < 0.15f ? cycle_age : 0.15f);
                    feel_view(&g_feel_st, &fi, sway);
#ifdef COD4PS2_DEV
                    {   /* development: what the sway does, for the PCSX2 checks */
                        static unsigned n;
                        if (++n % 90u == 0u) printf("feel: weapon %u ads %.2f breath %.2f speed %.0f cycle %u sway %.3f %.3f %.3f\n", w, (double)fi.ads, (double)fi.hold_breath, (double)fi.speed, (unsigned)sess.bob_cycle, (double)sway[0], (double)sway[1], (double)sway[2]);
                    }
#endif
                }
            }
            if (g_kk_n && g_profile.view_motion) {   /* the kick of the last shots moves the view, and settles */
                sway[0] += g_kick_st.vk_ang[0];
                sway[1] += g_kick_st.vk_ang[1];
            }
            cam.yaw = 1.5707963f - (aim_yaw + sway[1]) * 0.017453292f;
            cam.pitch = -(aim_pitch + sway[0]) * 0.017453292f;
            accum = 0.0f;
        }
#ifdef COD4PS2_DEV
        const uint32_t sim_start = ee_cycles();
#endif
        while (!net_drive && accum >= SIM_DT && steps < MAX_SIM_STEPS) {
            scene_tick(&cam, &pad, SIM_DT);
            accum -= SIM_DT;
            steps++;
            os.sim_ticks++;
        }
#ifdef COD4PS2_DEV
        perf_add(PERF_SIM, ee_cycles() - sim_start);
#endif
        if (steps == MAX_SIM_STEPS)
            accum = 0.0f;
        if (shot_active() && !net_drive) shot_camera(&cam);

        mem_frame_begin();   /* frame scratch arena (unused by the M1 scene, exercised for instrumentation) */

        gfx_begin_frame(gs, GS_SETREG_RGBAQ(0x78, 0x7E, 0x74, 0x00, 0x00));
        const uint32_t cyc0 = ee_cycles();
        perf_add(PERF_LOGIC, cyc0 - now);
        /* The timing test "NO PIXELS": VU1 and the GS get the same work, but nearly nothing is filled. */
        if (show_overlay == 3) gsKit_set_scissor(gs, GS_SETREG_SCISSOR(0, 1, 0, 1));   /* all zeros would mean "reset" to gsKit */
        /* The server is on another level: load its files, if the disc has them, as soon as the match's updates arrive, so that
         * it is done before a class is chosen. One frame goes out first to say so, as nothing is drawn while it loads. */
        static int load_told;
        const int load_due = in_game && sess.snaps_ok && sess.map_name[0] && strcmp(sess.map_name, g_map) != 0 && strcmp(sess.map_name, g_map_failed) != 0;
        if (!load_due) load_told = 0;
        else if (load_told) {
            load_told = 0;
            char nm[40];
            if (sscanf(sess.map_name, "%39[A-Za-z0-9_]", nm) == 1 && strcmp(nm, sess.map_name) == 0) {
                printf("map: loading %s (was %s)\n", nm, g_map);
                bench_cancel();   /* capture storage lives in the map arena */
                scene_unload_world(gs, mem_arena(ARENA_PERM));
                arena_reset(mem_arena(ARENA_MAP));
                overlay_font_reset();
                art_reset();
                snprintf(g_map, sizeof g_map, "%s", nm);
                clp_ok = 0;
                memset(&clp, 0, sizeof clp);
                load_world(&os, &clp, &clp_ok);
                seek_reset();
                scene_set_strips(g_profile.fix_strips);
                os.world_mode = clp_ok ? load_render(gs, &os, &clp) : 0;
                g_world_loaded = clp_ok && os.world_mode;
                players_load(gs, g_map);
                if (!g_world_loaded) { snprintf(g_map_failed, sizeof g_map_failed, "%s", nm); printf("map: %s has no usable PS2 data\n", nm); }
                else g_map_failed[0] = 0;
            } else snprintf(g_map_failed, sizeof g_map_failed, "%.39s", sess.map_name);
        }
        static OverlayLine friends[SESSION_ENTS < 24 ? SESSION_ENTS : 24];   /* team mates' name tags for this frame */
        unsigned n_friends = 0;
        const int map_ok = g_world_loaded && (!sess.map_name[0] || strcmp(sess.map_name, g_map) == 0);   /* only the converted level is on the disc */
        aim_update(&sess, &pad, net_drive, dt, net_ms);
        gfx_set_narrow_clear(g_profile.fix_setup);
        scene_set_bilinear(g_profile.bilinear);
        scene_set_pipe(g_profile.vu1_program);
        players_set_mid(!g_profile.players_detailed);
        scene_set_pressure(g_profile.auto_detail ? -1 : 0);
        scene_set_tuning(g_profile.perf_react, g_profile.perf_cut, g_profile.perf_floor);
        scene_set_tri_cap(g_profile.perf_cap);
        g_trace_stagger = g_profile.half_checks;
        scene_set_fixes(g_profile.fix_setup, g_profile.fix_overlap, g_profile.fix_clip, g_profile.fix_vu1, g_profile.fix_lists, g_profile.fix_sort);
        scene_set_fov(g_aim_fov);   /* aiming down sights narrows the view */
        static PlayerPose pose[SESSION_ENTS];
        static uint8_t pose_alive[SESSION_ENTS], drawn[SESSION_ENTS], hid_prev[1024];   /* hid_prev: last frame's hidden players, by entity number */
        static uint16_t pose_num[SESSION_ENTS];
        unsigned np = 0;
        g_seek.n = g_seek.at = g_seek.queued = 0;
        g_seek.sample = 0;
        /* The players are listed before the world is drawn, so that their hidden checks can run while it waits for VU1. */
        if (bench_replaying() && in_game) bench_cancel();
        const int replay = bench_replaying() && map_ok;
        static uint32_t frame_no;
        if (net_drive && map_ok) {
            static float walk[1024];           /* walk cycle position per entity number */
            static uint32_t died[1024], seen[1024];   /* when each corpse appeared, and the last frame it was there */
            frame_no++;
            static uint32_t walk_ms;
            const float walk_dt = walk_ms && net_ms - walk_ms < 200u ? (float)(net_ms - walk_ms) * 0.001f : 0.0f;
            walk_ms = net_ms;
            const int32_t span = sess.snap_time - sess.prev_snap_time;
            const int32_t rt = clock_time(&g_clock, net_ms);
            float alpha = span > 0 ? (float)(rt - sess.prev_snap_time) / (float)span : 1.0f;
            if (alpha < 0.0f) alpha = 0.0f;
            if (alpha > 1.0f) alpha = 1.0f;
            for (uint32_t q = 0; q < sess.n_ents; q++) {
                const struct SessEnt *e = &sess.ents[q];
                const int corpse = e->etype == 2;
                if (!corpse && (e->etype != 1 || e->num == sess.client_num)) continue;   /* never our own body (player entity numbers are client numbers; positions are not a safe test) */
                if (!corpse && (e->eflags & 4u)) continue;                              /* a dead player is shown by its corpse entity */
                PlayerPose *pp = &pose[np];
                float *p = pp->origin;
                p[0] = e->origin[0]; p[1] = e->origin[1]; p[2] = e->origin[2];
                pp->yaw = e->yaw;
                for (uint32_t k = 0; k < sess.n_prev; k++) {
                    const struct SessEnt *o = &sess.prev_ents[k];
                    if (o->num != e->num) continue;
                    const float dx = e->origin[0] - o->origin[0], dy = e->origin[1] - o->origin[1], dz = e->origin[2] - o->origin[2];
                    if (dx * dx + dy * dy + dz * dz < 200.0f * 200.0f) {   /* a jump (a respawn) is not smoothed */
                        for (int a = 0; a < 3; a++) p[a] = o->origin[a] + (e->origin[a] - o->origin[a]) * alpha;
                        float turn = e->yaw - o->yaw;
                        turn -= 360.0f * floorf((turn + 180.0f) / 360.0f);
                        pp->yaw = o->yaw + turn * alpha;
                    }
                    break;
                }
                const float speed = corpse ? 0.0f : sqrtf(e->velocity[0] * e->velocity[0] + e->velocity[1] * e->velocity[1]);
                pp->stance = corpse ? PLAYER_DEAD : (e->pm_flags & 1u) ? PLAYER_PRONE : (e->pm_flags & 2u) ? PLAYER_CROUCH : PLAYER_STAND;
                pp->moving = speed > 20.0f;
                pp->axis = !(e->eflags & 2u);
                pp->firing = !corpse && e->weapon_state == 5u && ((net_ms / 50u) & 1u);   /* weapon state 5: firing; flicker */
                pp->fall = 1.0f;
                if (corpse) {   /* a corpse that was not here last frame has just fallen */
                    const unsigned k = e->num & 1023u;
                    if (seen[k] + 1u != frame_no) died[k] = net_ms;
                    seen[k] = frame_no;
                    pp->fall = (float)(net_ms - died[k]) * (1.0f / 600.0f);
                    /* A body with no dropped weapon beside it (item entities are type 3) is not worth its drawing time once it has
                     * finished falling: many bodies in view cost frame rate. Client side only; the server still has it. */
                    static const uint32_t grace_ms[4] = { 1500u, 3000u, 6000u, 0xFFFFFFFFu };   /* OPTIONS > PERFORMANCE > BODIES WITHOUT A GUN */
                    if (net_ms - died[k] > grace_ms[g_profile.perf_bodies & 3]) {
                        int gun = 0;
                        for (uint32_t j = 0; j < sess.n_ents && !gun; j++) {
                            const struct SessEnt *it = &sess.ents[j];
                            if (it->etype != 3) continue;
                            const float ix = it->origin[0] - e->origin[0], iy = it->origin[1] - e->origin[1], iz = it->origin[2] - e->origin[2];
                            gun = ix * ix + iy * iy + iz * iz < CORPSE_GUN_RANGE * CORPSE_GUN_RANGE;
                        }
                        if (!gun) continue;
                    }
                }
                {   /* one walk cycle per stride, backwards when moving away from the way the body faces */
                    const float ahead = e->velocity[0] * cosf(pp->yaw * 0.017453292f) + e->velocity[1] * sinf(pp->yaw * 0.017453292f);
                    float *wk = &walk[e->num & 1023u];
                    if (pp->moving) *wk += (ahead < -0.3f * speed ? -walk_dt : walk_dt) * speed / (pp->stance == PLAYER_CROUCH ? 100.0f : 140.0f);
                    *wk -= floorf(*wk);
                    pp->phase = *wk;
                }
                if (g_profile.fix_players && !players_in_view(&cam, pp->origin)) continue;   /* off screen: never drawn, so never checked */
                pose_num[np] = e->num;
                pose_alive[np++] = (uint8_t)!corpse;
            }
        }
        if (replay) bench_restore(&cam, pose, &np, pose_num, pose_alive, hid_prev, g_seek.skip);
        /* Development bench with cod4ps2/stress.txt: synthetic players and effects, offline. NULL in a release build. */
        const BenchStress *const stress = map_ok && clp_ok && !in_game && !replay ? bench_stress() : NULL;
        if (stress) {
            frame_no++;
            const unsigned all = bench_stress_players(&cam, &clp, pose, pose_num, pose_alive);
            for (unsigned i = 0; i < all; i++) {
                if (g_profile.fix_players && !players_in_view(&cam, pose[i].origin)) continue;
                pose[np] = pose[i];
                pose_num[np] = pose_num[i];
                pose_alive[np++] = pose_alive[i];
            }
        }
        if ((net_drive || replay || stress) && map_ok) {
            {
                float at[SESSION_ENTS][3];
                uint8_t lying[SESSION_ENTS];
                unsigned na = 0;
                for (unsigned i = 0; i < np; i++) {
                    if (!pose_alive[i] || hid_prev[pose_num[i] & 1023u]) continue;   /* behind solid walls last frame: nothing to show */
                    memcpy(at[na], pose[i].origin, sizeof at[0]);
                    lying[na++] = pose[i].stance == PLAYER_PRONE;
                }
                scene_watch_players((const float (*)[3])at, lying, na);
            }
            if (clp_ok) {
                g_seek.eye[0] = cam.x / 0.0254f; g_seek.eye[1] = cam.z / 0.0254f; g_seek.eye[2] = cam.y / 0.0254f;
                if (!replay) for (unsigned i = 0; i < np; i++) {   /* a player behind walls last frame is looked at again every other frame (one frame late at worst) */
                    const unsigned k = pose_num[i] & 1023u;
                    g_seek.skip[i] = (uint8_t)(g_trace_stagger && hid_prev[k] && ((frame_no + k) & 1u));
                }
                seek_begin(&clp, pose, pose_num, np, hid_prev);
            }
        }
        if (in_game && map_ok) bench_capture(&cam, g_aim_fov, pose, np, pose_num, hid_prev, g_seek.skip, net_drive);
        const uint32_t world_t0 = ee_cycles();
        if (g_profile.fix_players) vu1_set_idle_work(seek_step);
        if (map_ok) scene_draw(gs, &cam, &ss);   /* another level's camera would float the Shipment geometry in the void */
        vu1_set_idle_work(NULL);
        perf_add(PERF_WORLD, ee_cycles() - world_t0);
        if ((net_drive || replay || stress) && map_ok) {
            float feet[SESSION_ENTS][3];
            unsigned nf = 0;
            while (seek_step()) {}   /* what the waits did not get through */
            if (g_seek.n) {
                unsigned kept = 0;
                for (unsigned i = 0; i < np; i++) {
                    hid_prev[pose_num[i] & 1023u] = g_seek.hidden[i];
                    if (g_seek.hidden[i]) continue;
                    pose[kept] = pose[i];
                    pose_num[kept] = pose_num[i];
                    pose_alive[kept++] = pose_alive[i];
                }
                np = kept;
            }
            const uint32_t pt0 = ee_cycles();
            const unsigned ptris = players_draw(gs, &cam, pose, np, drawn);
            perf_add(PERF_PLAYERS, ee_cycles() - pt0);
            (void)ptris;
            for (unsigned i = 0; i < np; i++)   /* no model (none converted, or over the budget): the old marker */
                if (!drawn[i] && pose_alive[i]) { memcpy(feet[nf], pose[i].origin, sizeof feet[nf]); nf++; }
            if (nf) scene_draw_markers(gs, &cam, (const float (*)[3])feet, nf, 16.0f, 70.0f, 0xd83020u);
        }
        if (net_drive && map_ok) {
            {   /* team mates (team modes: the same team as ours in the client-info strings): their names, in green, over their heads */
                const unsigned mine = sess.client_num < SESSION_CLIENTS ? sess.team[sess.client_num] : 0u;
                n_friends = 0;
                for (unsigned i = 0; i < np && (mine == 1u || mine == 2u) && n_friends < sizeof friends / sizeof friends[0]; i++) {
                    const unsigned c = pose_num[i];
                    if (!pose_alive[i] || c >= SESSION_CLIENTS || sess.team[c] != mine) continue;
                    const float head[3] = { pose[i].origin[0], pose[i].origin[1], pose[i].origin[2] + (pose[i].stance == PLAYER_STAND ? 78.0f : pose[i].stance == PLAYER_CROUCH ? 60.0f : 30.0f) };
                    float sx, sy;
                    if (!scene_project(&cam, head, &sx, &sy) || sx < 0.0f || sx > (float)gs->Width || sy < 0.0f || sy > (float)gs->Height) continue;
                    OverlayLine *l = &friends[n_friends++];
                    snprintf(l->text, sizeof l->text, "%.19s", sess.names[c][0] ? sess.names[c] : "FRIEND");
                    l->scale = 1; l->x = (int)sx - art_text_width(ART_NORMAL, l->text) / 2; l->y = (int)sy - 14;
                    l->rgba = GS_SETREG_RGBAQ(0x20, 0x80, 0x30, 0x80, 0);
                }
            }
            {   /* script waypoints (hud kind 13): a small marker at the world position */
                float wp[SESSION_HUD][3];
                unsigned nw = 0;
                for (uint32_t q = 0; q < sess.n_hud; q++) {
                    const struct SessHud *e = &sess.hud[q];
                    if (e->kind != 13 || e->color[3] == 0) continue;
                    wp[nw][0] = e->x; wp[nw][1] = e->y; wp[nw][2] = e->z; nw++;
                }
                if (nw) scene_draw_markers(gs, &cam, (const float (*)[3])wp, nw, 6.0f, 12.0f, 0xf0d020u);
            }
            {   /* grenades in flight, blasts and smoke clouds */
                float flying[SESSION_BLASTS][3];
                unsigned nm = 0;
                float since = (float)(net_ms - snap_rx_ms) * 0.001f;
                if (since > 0.1f) since = 0.1f;
                const float here[3] = { cam.x / 0.0254f, cam.z / 0.0254f, cam.y / 0.0254f };
                for (uint32_t q = 0; q < sess.n_blasts; q++) {
                    const struct SessBlast *b = &sess.blasts[q];
                    const unsigned kind = b->weapon < 256u && g_wt_kind[b->weapon] ? g_wt_kind[b->weapon] : FX_FRAG;
                    if (b->what == 1) {
                        for (int a = 0; a < 3; a++) flying[nm][a] = b->origin[a] + b->velocity[a] * since;
                        flying[nm++][2] -= 2.0f;
                    } else if (b->what == 3) {
                        const int32_t age = sess.snap_time - b->start;
                        fx_add(FX_SMOKE, 0x80000000u | (uint32_t)b->num << 20 | ((uint32_t)b->start & 0xfffffu), b->origin, net_ms, age > 0 ? (uint32_t)age : 0u);
                    } else if (kind == FX_SMOKE) {   /* the smoke grenade's own event: the cloud starts here (a CoD4x server sends nothing else) */
                        fx_add(FX_SMOKE, (uint32_t)b->num << 8 | b->seq, b->origin, net_ms, 0);
                    } else if (fx_add(kind > FX_CONCUSSION ? FX_FRAG : kind, (uint32_t)b->num << 8 | b->seq, b->origin, net_ms, 0)) {
                        const float dx = b->origin[0] - here[0], dy = b->origin[1] - here[1], dz = b->origin[2] - here[2];
                        const float d = sqrtf(dx * dx + dy * dy + dz * dz);
                        audio_boom(kind == FX_FLASHBANG, d < 300.0f ? 100u : (unsigned)(30000.0f / d));
                        printf("fx: blast kind %u at %.0f units\n", kind, (double)d);
                    }
                }
                if (nm) scene_draw_markers(gs, &cam, (const float (*)[3])flying, nm, 2.5f, 5.0f, 0x303824u);
                static uint32_t heard;   /* others' gunfire: fainter with distance, from the side it comes from */
                if (sess.shot_seq < heard) heard = sess.shot_seq;
                if (sess.shot_seq - heard > SESSION_SHOTS) heard = sess.shot_seq - SESSION_SHOTS;
                for (; heard < sess.shot_seq; heard++) {
                    const uint32_t k = heard % SESSION_SHOTS;
                    const float dx = sess.shots[k].origin[0] - here[0], dy = sess.shots[k].origin[1] - here[1], dz = sess.shots[k].origin[2] - here[2];
                    const float d = sqrtf(dx * dx + dy * dy + dz * dz);
                    const unsigned loud = (unsigned)(80.0f * 500.0f / (500.0f + d));
                    const float rel = atan2f(dy, dx) - (1.5707963f - cam.yaw);
                    audio_shot(sess.shots[k].weapon, loud < 6u ? 6u : loud, (int)(-80.0f * sinf(rel)), net_ms);
                }
                if (sess.perks & 0x800u) {   /* Bomb Squad: enemy C4 and claymores show through walls */
                    const unsigned mine = sess.client_num < SESSION_CLIENTS ? sess.team[sess.client_num] : 0u;
                    for (uint32_t q = 0; q < sess.n_blasts && n_friends < sizeof friends / sizeof friends[0]; q++) {
                        const struct SessBlast *b = &sess.blasts[q];
                        if (b->what != 1 || b->weapon >= 256u || (g_wt_kind[b->weapon] != 6 && g_wt_kind[b->weapon] != 7)) continue;
                        if (b->client == sess.client_num || ((mine == 1u || mine == 2u) && b->client < SESSION_CLIENTS && sess.team[b->client] == mine)) continue;
                        float sx, sy;
                        if (!scene_project(&cam, b->origin, &sx, &sy) || sx < 0.0f || sx > (float)gs->Width || sy < 0.0f || sy > (float)gs->Height) continue;
                        OverlayLine *l = &friends[n_friends++];
                        snprintf(l->text, sizeof l->text, "%s", g_wt_kind[b->weapon] == 6 ? "! C4" : "! CLAYMORE");
                        l->scale = 1; l->x = (int)sx - art_text_width(ART_NORMAL, l->text) / 2; l->y = (int)sy - 8;
                        l->rgba = GS_SETREG_RGBAQ(0x80, 0x20, 0x18, 0x80, 0);
                    }
                }
                const uint32_t fx_t0 = ee_cycles();
                fx_draw(gs, &cam, net_ms);
                perf_add(PERF_FX, ee_cycles() - fx_t0);
            }
        }
        if (stress) {
            const uint32_t fx_t0 = ee_cycles();
            bench_stress_fx(gs, &cam);
            perf_add(PERF_FX, ee_cycles() - fx_t0);
            const uint32_t f = bench_stress_frame();
            const float here[3] = { cam.x / 0.0254f, cam.z / 0.0254f, cam.y / 0.0254f };
            for (unsigned i = 0; bench_active() && i < stress->firing && i < np; i++)   /* others' gunfire, ten a second each at 30 FPS */
                if ((f + i) % 3u == 0u) {
                    const float dx = pose[i].origin[0] - here[0], dy = pose[i].origin[1] - here[1];
                    audio_shot(stress->weapon, (unsigned)(80.0f * 500.0f / (500.0f + sqrtf(dx * dx + dy * dy))), 0, net_ms);
                }
        }
        {   /* the held weapon, over the world: hidden when dead or not in a game */
            static float kick, lower;
            static unsigned last_weapon;
            static int32_t last_clip;
            const unsigned w = stress ? stress->weapon : net_drive && map_ok && sess.health > 0 && sess.ps_weapon < 256u ? (unsigned)sess.ps_weapon : 0u;
            viewmodel_select(gs, w, w ? sess.ps_camo : 0u);
            audio_select(w);
            if (w) {
                /* a shot is a drop in the held weapon's clip; weapon states 1-4 are raise/drop, 7-11 reloading, 22-24 sprinting */
                const unsigned ci = g_wt_ok ? g_wt_clip[w] : 128u;
                const int32_t clip = ci < 128u ? sess.inv_clip[ci] : 0;
                if (w == last_weapon && clip < last_clip) {
                    kick = 1.0f; audio_fire(); rumble(net_ms, 70u, 0u);
                    if (w <= g_kk_n) kick_fire(&g_kick_st, &g_kk[w - 1u], g_aim);
                }
                {   /* the recoil moves on, and the gun follows the weapon's own kick */
                    static uint32_t kick_ms;
                    float kdt = kick_ms ? (float)(net_ms - kick_ms) * 0.001f : 0.0f;
                    if (kdt > 0.1f) kdt = 0.1f;
                    kick_ms = net_ms;
                    if (w <= g_kk_n) kick_step(&g_kick_st, &g_kk[w - 1u], g_aim, kdt);
                }
                last_clip = clip;
                const unsigned ws = (unsigned)sess.weapon_state;
                static uint32_t reload_from;
                static int reload_empty, was_reloading;
                const int reloading = ws >= 7u && ws <= 11u;
                if (reloading && (!was_reloading || w != last_weapon)) { reload_from = net_ms; reload_empty = clip == 0; audio_reload(); }
                was_reloading = reloading;
                float reload = -1.0f;
                unsigned rms_ = viewmodel_reload_ms(reload_empty);
                if (sess.perks & 0x4u) rms_ /= 2u;   /* Sleight of Hand (perk_weapReloadMultiplier) */
                if (reloading && rms_) {   /* the original animation, stepped at 30 Hz; shell-by-shell reloads loop it */
                    unsigned t = ((net_ms - reload_from) / 33u) * 33u;
                    if (ws >= 9u) t %= rms_;
                    reload = t >= rms_ ? 1.0f : (float)t / (float)rms_;
                }
                const float want = (ws >= 15u && ws <= 20u) ? 1.0f : (reloading && !rms_) ? 0.55f : (ws >= 1u && ws <= 4u) ? 0.8f : (ws >= 22u && ws <= 24u && !viewmodel_has_sprint()) ? 0.4f : 0.0f;
                const float sprint = viewmodel_sprint(ws == 22u || ws == 23u, net_ms);   /* weapon states: into the sprint, looping */
                static uint32_t swing_from;   /* weapon states 12-14: a knife swing */
                static int was_melee;
                const int melee = ws >= 12u && ws <= 14u;
                if (melee && !was_melee) { swing_from = net_ms ? net_ms : 1u; rumble(net_ms, 0u, 140u); }
                was_melee = melee;
                float swing = -1.0f;
                if (swing_from && net_ms - swing_from < SWING_MS) swing = (float)(net_ms - swing_from) / (float)SWING_MS;
                else swing_from = 0;
                if (w != last_weapon) { kick = 0.0f; lower = 1.0f; }
                lower += (want - lower) * 0.2f;
                if (fabsf(want - lower) < 0.02f) lower = want;   /* settle exactly, so the resting weapon is not rebuilt every frame */
                if (kick < 0.03f) kick = 0.0f;
                if (stress) {   /* a shot every third frame, the recoil a function of the frame number alone */
                    const unsigned f = bench_stress_frame() % 3u;
                    kick = f == 0u ? 1.0f : f == 1u ? 0.75f : 0.5625f;
                    lower = 0.0f;
                    if (!f && bench_active()) audio_fire();
                }
                const float gun_kick = kick;   /* the gun is drawn in view space and kicks back as it always did; the view kicks by the weapon's own numbers */
                {
                    static unsigned frames;
                    const uint32_t t0 = ee_cycles();
                    (void)viewmodel_draw(gs, g_aim_fov, g_aim, gun_kick, lower, reload, sprint, swing);
                    frames++;
                    if (stress) frames = bench_stress_frame();   /* the same flash in every run */
                    perf_add(PERF_GUN, ee_cycles() - t0);
                    if (kick > 0.7f)   /* the first two frames after a shot */
                        viewmodel_flash(gs, g_aim_fov, g_aim, kick, frames);
                    if (swing >= 0.0f) fx_slash(gs, swing);
                }
                kick *= 0.75f;
            }
            last_weapon = w;
        }
        rumble_update(&sess, net_ms, g_profile.vibration && in_game && !menu_active());
        if (net_drive && map_ok) {
            if (sess.weap_flags & 0x40u) fx_wash(gs, 20, 140, 30, 48);   /* night vision worn */
            const uint32_t left = shock_left(net_ms);
            if (left && g_shock_kind == 1) {   /* flashbang: white, clearing over the last two thirds */
                const uint32_t clear = g_shock_ms * 2u / 3u + 1u;
                fx_wash(gs, 255, 255, 255, left >= clear ? 128u : left * 128u / clear);
            } else if (left && g_shock_kind == 2) fx_wash(gs, 190, 180, 150, 20u + (left > 1000u ? 40u : left / 25u));
            else if (left && g_shock_kind == 3) fx_wash(gs, 20, 10, 10, left > 500u ? 36u : left * 36u / 500u);
        }
        if (show_overlay == 3) gsKit_set_scissor(gs, GS_SETREG_SCISSOR(0, gs->Width - 1, 0, gs->Height - 1));
        const uint32_t cyc1 = ee_cycles();

        os.frame++;
        os.draw_tris = ss.draw_tris;
        os.drawn_quads = ss.drawn_quads;
        os.culled_quads = ss.culled_quads;
        os.vram_used = gfx_vram_used(gs);
        os.vram_tex = ss.vram_tex;
        os.w_batches_in_view = ss.w_batches_in_view; os.w_batches_drawn = ss.w_batches_drawn; os.w_tris_drawn = ss.w_tris_drawn; os.w_tris_backface = ss.w_tris_backface; os.w_budget = ss.w_budget;
        os.w_tris_over_budget = ss.w_tris_over_budget; os.w_tris_atest = ss.w_tris_atest; os.w_tris_decal = ss.w_tris_decal;
        os.w_tex_resident = ss.w_tex_resident; os.w_tex_total = ss.w_tex_total; os.w_tris_textured = ss.w_tris_textured;
        os.w_tour_index = ss.w_tour_index; os.w_tour_on = ss.w_tour_on; os.w_walk = ss.w_walk;
        os.pad_connected = pad.connected;
        os.pad_analog = pad.analog;
        os.fs_status = fs_last_status();
        os.cam_x = cam.x; os.cam_y = cam.y; os.cam_z = cam.z;
        os.cam_yaw = cam.yaw; os.cam_pitch = cam.pitch;
        if (net_drive) {
            OverlayLine hl[SESSION_HUD + 20];
            unsigned nl = 0;
            const int32_t srv_now = sess.snap_time + (int32_t)(net_ms - snap_rx_ms);
            for (uint32_t q = 0; q < sess.n_hud && nl < SESSION_HUD; q++) {
                const struct SessHud *e = &sess.hud[q];
                if (e->color[3] == 0 || (e->kind != 1 && e->kind != 2 && e->kind != 7 && e->kind != 8)) continue;
                char raw[40], txt[48];
                const char *lab = e->kind == 1 ? sess.loc[e->text & 511u] : sess.loc[e->label & 511u];
                if (strstr(lab, "MP_PLUS")) continue;   /* the server's score popup: ui/hud shows the experience gained */
                /* Announcements (a kill streak earned, the match's opening lines) are never hidden by the server: it gives them a
                 * time to decay, and it is for the client to take them away then. */
                unsigned alpha = e->color[3];
                if (e->fx_birth && (e->fx_decay_at || e->fx_decay_ms)) {
                    /* no longer than ANNOUNCE_MS, whatever the server asks (the stock scripts ask for five seconds) */
                    int32_t end = (int32_t)e->fx_decay_at + (int32_t)e->fx_decay_ms, from = e->fx_decay_at;
                    if (end > ANNOUNCE_MS) end = ANNOUNCE_MS;
                    if (from > end - ANNOUNCE_FADE_MS) from = end > ANNOUNCE_FADE_MS ? end - ANNOUNCE_FADE_MS : 0;
                    const int32_t age = srv_now - e->fx_birth;
                    if (age >= end) continue;
                    if (age > from) alpha = alpha * (unsigned)(end - age) / (unsigned)(end - from);
                }
                hud_label(lab, raw, sizeof raw);
                if (e->kind == 2) snprintf(txt, sizeof txt, "%s %d", raw, (int)e->value);
                else if (e->kind == 7 || e->kind == 8) {
                    int32_t ms = e->kind == 7 ? e->time - srv_now : srv_now - e->time;
                    if (ms < 0) ms = 0;
                    snprintf(txt, sizeof txt, "%s %d:%02d", raw, (int)(ms / 60000), (int)((ms / 1000) % 60));
                } else snprintf(txt, sizeof txt, "%s", raw);
                if (!txt[0]) continue;
                OverlayLine *l = &hl[nl++];
                const int sc = e->font_scale >= 1.3f ? 2 : 1;
                int tw = art_text_width(sc == 2 ? ART_BIG : ART_NORMAL, txt);
                const float kx = (float)gs->Width / 640.0f, ky = (float)gs->Height / 480.0f;
                const int hz = (e->align_screen >> 3) & 7, vt = e->align_screen & 7;   /* hud screen alignment: 0 subleft/subtop, 1 left/top, 2 center/middle, 3 right/bottom */
                int x = (int)(e->x * kx), y = (int)(e->y * ky);
                if (hz == 2 || hz == 7) x += (int)gs->Width / 2; else if (hz == 3) x += (int)gs->Width;
                if (vt == 2 || vt == 7) y += (int)gs->Height / 2; else if (vt == 3) y += (int)gs->Height;
                const int ax = (e->align_org >> 2) & 3;
                if (ax == 1) x -= tw / 2; else if (ax == 2) x -= tw;
                l->x = x; l->y = y; l->scale = sc;
                l->rgba = GS_SETREG_RGBAQ(e->color[0] >> 1, e->color[1] >> 1, e->color[2] >> 1, (alpha >> 1), 0);
                snprintf(l->text, sizeof l->text, "%s", txt);
            }
            {   /* our own kills and deaths, for the barracks */
                static uint32_t counted;
                if (sess.kill_seq < counted) counted = sess.kill_seq;
                if (sess.kill_seq - counted > SESSION_KILLS) counted = sess.kill_seq - SESSION_KILLS;
                for (; counted < sess.kill_seq; counted++) {
                    const uint32_t k = counted % SESSION_KILLS;
                    const int of_me = sess.kills[k].victim == sess.client_num;
                    const int by_me = !of_me && sess.kills[k].killer == sess.client_num;
                    if (conn.state == CONN_COD4X && profile_kill(&g_profile, &g_match, by_me, of_me, sess.kills[k].headshot)) {
                        g_profile_changed = 1;
                        if (by_me && sess.kills[k].headshot) {   /* toward the held weapon's camouflages: a headshot notice names none */
                            char name[32];
                            hud_weapon_name(sess.ps_weapon, name, sizeof name);
                            const char *ref = strncmp(name, "gl_", 3) == 0 ? name + 3 : name;
                            const ProgCamo *c = prog_camo(ref, strcspn(ref, "_"));
                            if (c) profile_set(&g_profile, c->stat, profile_get(&g_profile, c->stat) + 1);
                        }
                    }
                }
            }
            static HudState hs;
            static char dpad[64];
            memset(&hs, 0, sizeof hs);
            hs.s = &sess; hs.now = net_ms; hs.dpad = dpad;
            hs.gametype = conn.state == CONN_COD4X ? x4.gs.gametype : "";
            hs.time_left = -1;
            hs.xp = profile_get(&g_profile, STAT_XP);
            if (sess.game_end_ms > 0) {
                hs.time_left = sess.game_end_ms - (sess.snap_time + (int32_t)(net_ms - snap_rx_ms));
                if (hs.time_left < 0) hs.time_left = 0;
            }
            hs.clip = hs.stock = hs.frags = hs.specials = -1;
            hs.weapon = (sess.ps_weapon ? sess.ps_weapon : sess.inv_selected) & 255u;
            dpad[0] = 0;
            {   /* free-for-all counts each player's own score: ask for the scoreboard now and then */
                static uint32_t asked_ms;
                if (strcmp(hs.gametype, "dm") == 0 && net_ms - asked_ms >= 3000u) { asked_ms = net_ms; session_command(&sess, "score"); }
            }
            {   /* ammo: the lowest clip type with rounds, and the matching stock (the table order is not known here: a guess) */
                int ci = -1, ai = -1, ai_sel = -1, learned_ci = 0, learned_ai = 0;
                {   /* learn the held weapon's clip and ammo types from what changes: a clip that drops while fire is held, and a clip that rises while a stock type drops (a reload) */
                    static int32_t pc[128], pa[128];
                    static uint8_t lc[256], la[256];
                    const unsigned hw = (sess.ps_weapon ? sess.ps_weapon : sess.inv_selected) & 255u;
                    const int fire = (pad.down & PB_R2) != 0;
                    int up_k = -1, dn_a = -1;
                    for (int k = 1; k < 128; k++) {
                        if (fire && hw && sess.inv_clip[k] < pc[k]) lc[hw] = (uint8_t)k;
                        if (sess.inv_clip[k] > pc[k] && pc[k] > 0) up_k = k;
                        if (sess.inv_ammo[k] < pa[k]) dn_a = k;
                    }
                    if (hw && up_k >= 0 && dn_a >= 0) { lc[hw] = (uint8_t)up_k; la[hw] = (uint8_t)dn_a; }
                    for (int k = 1; k < 128; k++) { pc[k] = sess.inv_clip[k]; pa[k] = sess.inv_ammo[k]; }
                    if (hw && lc[hw]) learned_ci = lc[hw];
                    if (hw && la[hw]) learned_ai = la[hw];
                }
                for (int k = 1; k < 128; k++) if (sess.inv_clip[k] > 0) { ci = k; break; }
                {   /* clip types are numbered in weapon-index order, so when the owned weapons and the non-empty clip types match one to one the selected weapon's rank picks its clip */
                    int owned = 0, rank = -1, nclip = 0, clips[128];
                    for (unsigned w = 1; w < 256u; w++) {
                        if (!((sess.inv_owned[w >> 5] >> (w & 31u)) & 1u)) continue;
                        if (w == (sess.ps_weapon ? sess.ps_weapon : sess.inv_selected)) rank = owned;
                        owned++;
                    }
                    for (int k = 1; k < 128; k++) if (sess.inv_clip[k] > 0) clips[nclip++] = k;
                    if (rank >= 0 && owned == nclip) ci = clips[rank];
                    {   /* stock: the same ordering, when every owned weapon has its own non-empty ammo type */
                        int na = 0, ams[128];
                        for (int k = 1; k < 128; k++) if (sess.inv_ammo[k] > 0) ams[na++] = k;
                        if (rank >= 0 && na == owned) ai_sel = ams[rank];
                    }
                }


                {
                    const unsigned hw2 = (sess.ps_weapon ? sess.ps_weapon : sess.inv_selected) & 255u;
                    if (g_wt_ok && hw2 && g_wt_clip[hw2] < 128 && g_wt_ammo[hw2] < 128) { learned_ci = g_wt_clip[hw2]; learned_ai = g_wt_ammo[hw2]; }
                }
                if (learned_ci) ci = learned_ci;
                if (learned_ai) ai_sel = learned_ai;
                if (ai_sel >= 0) ai = ai_sel; else for (int k = 1; k < 128; k++) if (sess.inv_ammo[k] > 0) { ai = k; break; }
                if (ci >= 0 || ai >= 0) {
                    hs.clip = ci >= 0 ? (int)sess.inv_clip[ci] : 0;
                    hs.stock = ai >= 0 ? (int)sess.inv_ammo[ai] : 0;
                }
            }
            if (g_wt_ok) {   /* grenades left (R1 frag, L1 special) and what the d-pad slots hold */
                static const char *const kinds[8] = { "Item", "Frag", "Smoke", "Flash", "Stun", "Launcher", "C4", "Claymore" };
                for (unsigned w = 1; w < 256u; w++) {
                    if (!((sess.inv_owned[w >> 5] >> (w & 31u)) & 1u) || !g_wt_kind[w] || g_wt_kind[w] > FX_CONCUSSION) continue;
                    const int n = (g_wt_clip[w] < 128 ? (int)sess.inv_clip[g_wt_clip[w]] : 0) + (g_wt_ammo[w] < 128 ? (int)sess.inv_ammo[g_wt_ammo[w]] : 0);
                    if (g_wt_kind[w] == FX_FRAG) hs.frags = n;
                    else { hs.specials = n; hs.special_smoke = g_wt_kind[w] == FX_SMOKE; }
                }
                static const char *const arrow[4] = { "Up", "Down", "Left", "Right" };
                int len = 0;
                const unsigned held = sess.ps_weapon < 256u ? sess.ps_weapon : 0u;
                for (int k = 0; k < 4 && len < 40; k++) {
                    const char *what = NULL;
                    const unsigned p = sess.slot_param[k];
                    if (sess.slot_type[k] == 1 && p && p < 256u && ((sess.inv_owned[p >> 5] >> (p & 31u)) & 1u)) what = kinds[g_wt_kind[p] & 7u];
                    else if (sess.slot_type[k] == 2 && g_wt_alt[held]) what = "Launcher";
                    else if (sess.slot_type[k] == 3) what = "Night vision";
                    if (what) len += snprintf(dpad + len, sizeof dpad - (size_t)len, "%s%s: %s", len ? "   " : "", arrow[k], what);
                }
            }
            if (nl < SESSION_HUD + 15) {   /* the nearest script waypoint: its distance in metres (cod units are inches) */
                float best = -1.0f, best_rel = 0.0f;
                for (uint32_t q = 0; q < sess.n_hud; q++) {
                    const struct SessHud *e = &sess.hud[q];
                    if (e->kind != 13 || e->color[3] == 0) continue;
                    const float dx = e->x - sess.origin[0], dy = e->y - sess.origin[1], dz = e->z - sess.origin[2];
                    const float d = sqrtf(dx * dx + dy * dy + dz * dz) * 0.0254f;
                    if (best < 0.0f || d < best) {
                        best = d;
                        best_rel = atan2f(dy, dx) * 57.29578f - sess.viewangles[1];   /* cod yaw grows counter-clockwise: positive = to the left */
                        while (best_rel > 180.0f) best_rel -= 360.0f;
                        while (best_rel < -180.0f) best_rel += 360.0f;
                    }
                }
                if (best >= 0.0f) {
                    OverlayLine *l = &hl[nl++];
                    snprintf(l->text, sizeof l->text, "%sOBJ %dM%s", best_rel > 50.0f ? "< " : "", (int)best, best_rel < -50.0f ? " >" : "");
                    l->scale = 1; l->x = (int)gs->Width / 2 - art_text_width(ART_NORMAL, l->text) / 2; l->y = 68;
                    l->rgba = GS_SETREG_RGBAQ(0xF0, 0xD0, 0x20, 0x80, 0);
                }
            }
            for (uint32_t q = 0, nw = 0; q < sess.n_hud && nw < 4u && nl < SESSION_HUD + 20; q++) {   /* waypoint icons: a marker where the waypoint projects, held at the screen edge with an arrow when it is off screen or behind */
                const struct SessHud *e = &sess.hud[q];
                if (e->kind != 13 || e->color[3] == 0) continue;
                nw++;
                const float wp3[3] = { e->x, e->y, e->z };
                float sx, sy;
                const int front = scene_project(&cam, wp3, &sx, &sy);
                const float kx = (float)gs->Width / 512.0f, ky = (float)gs->Height / 448.0f;
                int px = (int)(sx * kx), py = (int)(sy * ky);
                const char *glyph = "V";
                if (!front || px < 16 || px > (int)gs->Width - 24 || py < 16 || py > (int)gs->Height - 24) {
                    glyph = px < (int)gs->Width / 2 ? "<" : ">";
                    px = px < (int)gs->Width / 2 ? 8 : (int)gs->Width - 20;
                    if (py < 70) py = 70;
                    if (py > (int)gs->Height - 60) py = (int)gs->Height - 60;
                }
                OverlayLine *l = &hl[nl++];
                snprintf(l->text, sizeof l->text, "%s", glyph);
                l->scale = 2; l->x = px; l->y = py;
                l->rgba = GS_SETREG_RGBAQ(e->color[0] >> 1, e->color[1] >> 1, e->color[2] >> 1, 0x80, 0);
            }
            if (!map_ok && !load_due) {   /* the server rotated to a level this build has no assets for: say so instead of drawing it against the wrong world */
                nl = 0;
                OverlayLine *l = &hl[nl++];
                snprintf(l->text, sizeof l->text, "MAP %.24s HAS NO PS2 DATA", sess.map_name);
                l->scale = 2; l->x = (int)gs->Width / 2 - art_text_width(ART_BIG, l->text) / 2; l->y = (int)gs->Height / 2;
                l->rgba = GS_SETREG_RGBAQ(0xF0, 0x60, 0x40, 0x80, 0);
            }
            const int clear = !menu_active();   /* nothing of the HUD behind a menu */
            if (map_ok && clear) hud_draw(gs, &hs);
            for (unsigned i = 0; clear && i < nl; i++) {   /* the shadow fades with the text */
                const int font = hl[i].scale == 2 ? ART_BIG : ART_NORMAL;
                const unsigned a = (unsigned)(hl[i].rgba >> 24) & 0xFFu;
                art_text(gs, font, hl[i].x + 1, hl[i].y + 1, GS_SETREG_RGBAQ(0, 0, 0, a * 0x68u / 0x80u, 0), hl[i].text);
                art_text(gs, font, hl[i].x, hl[i].y, hl[i].rgba, hl[i].text);
            }
            for (unsigned i = 0; clear && map_ok && i < n_friends; i++) art_shadow_text(gs, ART_NORMAL, friends[i].x, friends[i].y, friends[i].rgba, friends[i].text);
            if (map_ok && clear) {
                hits_draw(gs, &sess, aim_yaw, net_ms);
                if (!(pad.down & PB_SELECT)) hud_feed(gs, &sess, net_ms);
            }
            gs->PrimAlphaEnable = GS_SETTING_OFF;
        }
        if (stress) {   /* the living player's HUD with a full kill feed */
            sess.health = 100;
            sess.client_num = 0;
            sess.kill_seq = SESSION_KILLS;
            for (unsigned k = 0; k < SESSION_KILLS; k++) {
                sess.kills[k].killer = (uint16_t)(1u + k);
                sess.kills[k].victim = (uint16_t)(5u + k);
                sess.kills[k].weapon = (uint16_t)stress->weapon;
                snprintf(sess.names[1u + k], sizeof sess.names[0], "PLAYER %u", 1u + k);
                snprintf(sess.names[5u + k], sizeof sess.names[0], "PLAYER %u", 5u + k);
            }
            static HudState sh;
            sh.s = &sess; sh.now = 100000u; sh.gametype = "war"; sh.dpad = ""; sh.time_left = 300000;
            sh.clip = 30; sh.stock = 120; sh.weapon = stress->weapon; sh.frags = 1; sh.specials = 1;
            hud_draw(gs, &sh);
            hud_feed(gs, &sess, sh.now);
            gs->PrimAlphaEnable = GS_SETTING_OFF;
        }
        {   /* The scoreboard: while Select is held, and by itself when the match is over (the player state is then the
             * intermission's, with no health, so this is not part of the living player's HUD). The server sends the
             * rows when asked. */
            const int over = in_game && sess.pm_type == PM_INTERMISSION;
            if (in_game && !menu_active() && (over || (pad.down & PB_SELECT))) {
                static uint32_t asked_ms;
                if ((pad.pressed & PB_SELECT) || net_ms - asked_ms >= 2000u) { asked_ms = net_ms; session_command(&sess, "score"); }
                hud_scoreboard(gs, &sess, conn.state == CONN_COD4X ? x4.gs.gametype : "");
                gs->PrimAlphaEnable = GS_SETTING_OFF;
            }
        }
        if (conn_started && !in_game && !menu_active()) {   /* joining, or the server was lost and we are trying again */
            OverlayLine l;
            snprintf(l.text, sizeof l.text, "CONNECTING TO SERVER...");
            l.scale = 2; l.x = (int)gs->Width / 2 - 138; l.y = (int)gs->Height - 90;
            l.rgba = GS_SETREG_RGBAQ(0xF0, 0xD0, 0x30, 0x80, 0);
            overlay_table(gs, l.x - 8, l.y - 6, l.x + 284, l.y + 22, &l, 1);
        }
        if (menu_joining()) {
            if (in_game) menu_close();   /* play */
            else join_status(&join_to, net_state() == NET_READY, conn_started, &conn, &x4, x4_fields_ok);
        }
        menu_draw(gs);
        if (load_due) {
            OverlayLine l = { .scale = 2 };
            snprintf(l.text, sizeof l.text, "LOADING %.24s", sess.map_name);
            l.x = (int)gs->Width / 2 - (int)strlen(l.text) * 6; l.y = (int)gs->Height / 2 - 8;
            l.rgba = GS_SETREG_RGBAQ(0xF0, 0xD0, 0x30, 0x80, 0);
            overlay_table(gs, l.x - 8, l.y - 6, l.x + (int)strlen(l.text) * 12 + 8, l.y + 22, &l, 1);
            load_told = 1;
        }
        {   /* stats the server sent: written now and then, not every time */
            static uint32_t saved_ms;
            if (g_profile_changed && !menu_active() && net_ms - saved_ms > 60000u) { saved_ms = net_ms; profile_save(); }
        }
        {   /* A console has no log to read: with the debug overlay on, say when frames take far too long or VU1 was given up. */
            static unsigned slow;
            slow = frame_ms > 100.0f ? slow + 1u : 0u;
            if (show_overlay == 1 && (slow >= 3u || vu1_fault())) {
                OverlayLine l[2];
                snprintf(l[0].text, sizeof l[0].text, "FRAME %.0f SCENE %.0f VU %.0f FLIP %.0f MS", (double)frame_ms, (double)os.ms_scene, (double)os.ms_vu, (double)os.ms_flip);
                snprintf(l[1].text, sizeof l[1].text, "%.47s", vu1_fault() ? vu1_fault() : "");
                for (int i = 0; i < 2; i++) { l[i].x = 16; l[i].y = (int)gs->Height - 150 + 18 * i; l[i].scale = 2; l[i].rgba = GS_SETREG_RGBAQ(0xF0, 0xD0, 0x30, 0x80, 0); }
                overlay_labels(gs, l, vu1_fault() ? 2u : 1u);
            }
        }
#ifndef COD4PS2_NO_OVERLAY
        if (show_overlay >= 2 && !(pad.down & PB_SELECT) && !menu_active()) {
            perf_draw(gs, show_overlay == 3, ss.w_vu_batches, ss.w_vu_tris, scene_solid_limit(), scene_solid_tri_limit(), ss.w_tris_over_budget);
        }
        if (show_overlay == 1 && !(pad.down & PB_SELECT) && !menu_active()) {
            /* The numbers are latched ~4 times a second: values rewritten every frame read as a flickering panel. */
            if ((os.frame & 15u) == 1u) os_shown = os;
            os_shown.frame = os.frame;
            overlay_draw(gs, &os_shown);
        }
#endif

        perf_add(PERF_HUD, ee_cycles() - cyc1);
        vu1_wait(PERF_WAIT_END);   /* the last chain of the world may still be drawing; nothing else may go to the GS before */
        const uint32_t cyc2 = ee_cycles();
        const float work_ms = (float)(cyc2 - now) * (1000.0f / (float)EE_HZ);
        if (map_ok && show_overlay < 2 && !bench_fixed()) scene_frame_time(work_ms);
        const unsigned held = pace.hold;
        const uint32_t flip = gfx_end_frame(gs, held);
        frame_pace_update(&pace, flip, flip - now - perf_pending(PERF_VSYNC), field_cycles);
        if (pace.hold != held && !bench_active())
            printf("pacing: two-field hold %s at frame %lu (work %.1f ms)\n",
                   pace.hold ? "on" : "off", (unsigned long)os.frame, work_ms);
        bench_flip(gs, g_map, now, flip, map_ok, in_game, net_drive, show_overlay, g_profile.vu1_program, held, pace.hold);
        if (!bench_active()) shot_after_flip(gs);
        {
            const float k = 1000.0f / (float)EE_HZ;   /* shown one frame late: it is measured after the overlay was drawn */
            os.ms_scene = (float)(cyc1 - cyc0) * k; os.ms_cull = (float)ss.w_cyc_cull * k; os.ms_xform = (float)ss.w_cyc_xform * k;
            os.ms_vu = (float)ss.w_cyc_vu * k; os.w_vu_batches = ss.w_vu_batches; os.w_vu_tris = ss.w_vu_tris; os.w_vu_chunks = ss.w_vu_chunks;
            os.ms_tri = (float)ss.w_cyc_tri * k; os.ms_list = (float)ss.w_cyc_list * k; os.ms_flip = (float)(ee_cycles() - cyc2) * k;
        }

        if (!bench_active() && (os.frame % 300) == 0)
            printf("frame %lu fps %.1f avg %.1f ms max %.1f ms tris %u arena %u/%u KiB solid cap %u batches %u tris\n",
                   (unsigned long)os.frame, os.fps, os.ms_avg, os.ms_max, os.draw_tris,
                   (unsigned)(mem_arena_peak_total() / 1024), (unsigned)(mem_arena_total() / 1024), scene_solid_limit(), scene_solid_tri_limit());
    }
    return 0;
}
