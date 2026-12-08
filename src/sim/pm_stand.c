/* CoD4PS2 - standing ground/air player movement. Written from reading cod4-decomp (GPL-3.0-only, c468876)
 * crates/sim/src/pm/{slide,walk,single,jump,params}.rs: PM_SlideMove, PM_StepSlideMove, PM_Friction, PM_Accelerate,
 * PM_WalkMove, PM_AirMove, PM_GroundTrace, Jump_Check/Start with default parameters (g_speed 190, gravity 800, friction 5.5,
 * stopspeed 100, jump_height 39, step 18, accel 9 walking / 1 in air).
 * Sprint (stamina budget, start/end rules, speed scales) is ported from sprint.rs without weapon, ADS, lean or shell-shock inputs.
 * Prone: the stance request logic (duck.rs stance_request), the 30-high hull, eye 11 and speed x0.15 are ported, and PlayerProneAllowed /
 * BG_CheckProne (prone.rs check_prone) decides whether the body fits; the torso/waist pitches it computes are not used. NOT ported: prone turn
 * limits (BG_CheckProneTurned), PM_VerifyPronePosition after slides, the enter-prone nudge, prone view pitch, ADS scales, ladders, mantling, jump slowdown/step rules (JUMPING flag),
 * hard landing and fall damage, knockback, view-height smoothing, verify_position, PM_CorrectAllSolid, entity touches. */
#include "sim/pm_stand.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GRAVITY 800.0f
#define SPEED 190.0f
#define FRICTION 5.5f
#define STOPSPEED 100.0f
#define JUMP_HEIGHT 39.0f
#define STEP_SIZE 18.0f
#define ACCEL_WALK 9.0f
#define ACCEL_AIR 1.0f
#define INERTIA_MAX 50.0f
#define EQUAL_EPS 0.001f
#define MAX_CLIP_PLANES 8
#define MAX_STEP_MSEC 66

static const float k_mins[3] = { -15.0f, -15.0f, 0.0f };
static float k_maxs[3] = { 15.0f, 15.0f, 70.0f };   /* z follows the stance (70 stand, 50 crouch) */

typedef struct {
    float forward[3], right[3];
    float frametime;
    int walking, ground_plane;
    ClpTrace ground_trace;
} Pml;

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void mad3(float *o, const float *a, float s, const float *b) { for (int i = 0; i < 3; i++) o[i] = a[i] + b[i] * s; }
static void lerp3(float *o, const float *a, const float *b, float t) { for (int i = 0; i < 3; i++) o[i] = (b[i] - a[i]) * t + a[i]; }
static float len3(const float *a) { return sqrtf(dot3(a, a)); }

static void trace_body(const Clp *c, ClpTrace *t, const float *s, const float *e)
{
    clp_box_trace(c, t, s, e, k_mins, k_maxs, CLP_MASK_PLAYERSOLID);
}

static void clip_velocity(float *out, const float *v, const float *n)
{
    float parallel = dot3(v, n);
    parallel -= fabsf(parallel) * EQUAL_EPS;
    mad3(out, v, -parallel, n);
}

static void project_velocity(float *out, const float *v, const float *n)
{
    float len_sq_2d = v[0] * v[0] + v[1] * v[1];
    if (fabsf(n[2]) < EQUAL_EPS || len_sq_2d == 0.0f) { memcpy(out, v, 12); return; }
    float new_z = -(n[1] * v[1] + n[0] * v[0]) / n[2];
    float adj[3] = { v[0], v[1], new_z };
    float original_sq = v[2] * v[2] + len_sq_2d, adjusted_sq = new_z * new_z + len_sq_2d;
    float s = sqrtf(original_sq / adjusted_sq);
    if (s < 1.0f || new_z < 0.0f || v[2] > 0.0f) { for (int i = 0; i < 3; i++) out[i] = adj[i] * s; }
    else memcpy(out, v, 12);
}

static void friction(PmState *ps, const Pml *pml)
{
    float vec[3] = { ps->velocity[0], ps->velocity[1], ps->velocity[2] };
    if (pml->walking) vec[2] = 0.0f;
    float speed = len3(vec);
    if (speed < 1.0f) { ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0.0f; return; }
    float drop = 0.0f;
    if (pml->walking) {   /* slick surfaces / knockback / hard landing / jumping reductions are not ported */
        float control = STOPSPEED <= speed ? speed : STOPSPEED;
        drop = control * FRICTION * pml->frametime + drop;
    }
    float ns = speed - drop;
    if (ns < 0.0f) ns = 0.0f;
    float s = ns / speed;
    for (int i = 0; i < 3; i++) ps->velocity[i] *= s;
}

static void accelerate(PmState *ps, const Pml *pml, const float wishdir[3], float wishspeed, float accel)
{
    float current = dot3(ps->velocity, wishdir);
    float add_speed = wishspeed - current;
    if (add_speed <= 0.0f) return;
    float control = STOPSPEED <= wishspeed ? wishspeed : STOPSPEED;
    float accel_speed = accel * pml->frametime * control;
    if (accel_speed > add_speed) accel_speed = add_speed;
    /* PM_PlayerInertia */
    if (accel_speed > INERTIA_MAX) {
        float old_sq = ps->old_velocity[1] * ps->old_velocity[1] + ps->old_velocity[0] * ps->old_velocity[0];
        if (old_sq >= 0.0001f) {
            float vx = accel_speed * wishdir[0] + ps->velocity[0], vy = accel_speed * wishdir[1] + ps->velocity[1];
            float new_sq = vy * vy + vx * vx;
            float len = sqrtf(new_sq * old_sq);
            float dot_angle = vy * ps->old_velocity[1] + vx * ps->old_velocity[0];
            if (!(dot_angle >= 0.0f * len)) accel_speed = INERTIA_MAX;   /* inertia_angle = 0 */
        }
    }
    mad3(ps->velocity, ps->velocity, accel_speed, wishdir);
}

static int slide_move(const Clp *c, PmState *ps, Pml *pml, int gravity)
{
    float primal[3], end_velocity[3];
    memcpy(primal, ps->velocity, 12);
    memcpy(end_velocity, ps->velocity, 12);
    if (gravity) {
        end_velocity[2] -= GRAVITY * pml->frametime;
        ps->velocity[2] = (ps->velocity[2] + end_velocity[2]) * 0.5f;
        primal[2] = end_velocity[2];
        if (pml->ground_plane) clip_velocity(ps->velocity, ps->velocity, pml->ground_trace.normal);
    }
    float time_left = pml->frametime;
    float planes[MAX_CLIP_PLANES][3];
    int num_planes = 0;
    if (pml->ground_plane) { memcpy(planes[0], pml->ground_trace.normal, 12); num_planes = 1; }
    {
        float l = len3(ps->velocity);
        for (int i = 0; i < 3; i++) planes[num_planes][i] = l == 0.0f ? ps->velocity[i] : ps->velocity[i] * (1.0f / l);
        num_planes++;
    }
    int bump = 0;
    while (bump < 4) {
        float end[3];
        mad3(end, ps->origin, time_left, ps->velocity);
        ClpTrace t;
        trace_body(c, &t, ps->origin, end);
        if (t.all_solid) { ps->velocity[2] = 0.0f; return 1; }
        if (t.fraction > 0.0f) lerp3(ps->origin, ps->origin, end, t.fraction);
        if (t.fraction == 1.0f) break;
        time_left -= time_left * t.fraction;
        if (num_planes >= MAX_CLIP_PLANES) { ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0.0f; return 1; }
        int i = 0;
        while (i < num_planes) {
            if (dot3(t.normal, planes[i]) > 0.999f) {
                clip_velocity(ps->velocity, ps->velocity, t.normal);
                for (int k = 0; k < 3; k++) ps->velocity[k] = t.normal[k] + ps->velocity[k];
                break;
            }
            i++;
        }
        if (i >= num_planes) {
            memcpy(planes[num_planes], t.normal, 12);
            num_planes++;
            /* PM_PermuteRestrictiveClipPlanes */
            int order[MAX_CLIP_PLANES];
            float parallel[MAX_CLIP_PLANES];
            for (int p = 0; p < num_planes; p++) {
                parallel[p] = dot3(ps->velocity, planes[p]);
                int at = p;
                while (at != 0 && parallel[p] <= parallel[order[at - 1]]) { order[at] = order[at - 1]; at--; }
                order[at] = p;
            }
            float into = parallel[order[0]];
            if (into < 0.1f) {
                float clip_v[3], end_clip_v[3];
                clip_velocity(clip_v, ps->velocity, planes[order[0]]);
                clip_velocity(end_clip_v, end_velocity, planes[order[0]]);
                for (int j = 1; j < num_planes; j++) {
                    if (dot3(clip_v, planes[order[j]]) >= 0.1f) continue;
                    clip_velocity(clip_v, clip_v, planes[order[j]]);
                    clip_velocity(end_clip_v, end_clip_v, planes[order[j]]);
                    if (dot3(clip_v, planes[order[0]]) >= 0.0f) continue;
                    const float *a = planes[order[0]], *b = planes[order[j]];
                    float dir[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
                    float dl = len3(dir);
                    if (dl != 0.0f) for (int k = 0; k < 3; k++) dir[k] *= 1.0f / dl;
                    float d1 = dot3(dir, ps->velocity), d2 = dot3(dir, end_velocity);
                    for (int k = 0; k < 3; k++) { clip_v[k] = dir[k] * d1; end_clip_v[k] = dir[k] * d2; }
                    for (int k = 1; k < num_planes; k++)
                        if (k != j && dot3(clip_v, planes[order[k]]) < 0.1f) { ps->velocity[0] = ps->velocity[1] = ps->velocity[2] = 0.0f; return 1; }
                }
                memcpy(ps->velocity, clip_v, 12);
                memcpy(end_velocity, end_clip_v, 12);
            }
        }
        bump++;
    }
    if (gravity) memcpy(ps->velocity, end_velocity, 12);
    (void)primal;   /* only restored while pm_time != 0 (knockback / hard landing), not ported */
    return bump != 0;
}

static void step_slide_move(const Clp *c, PmState *ps, Pml *pml, int gravity)
{
    float step_amount = 0.0f;
    int had_ground = pml->ground_plane;
    float start_o[3], start_v[3];
    memcpy(start_o, ps->origin, 12);
    memcpy(start_v, ps->velocity, 12);
    int bumped = slide_move(c, ps, pml, gravity);
    float step_size = STEP_SIZE;
    if (!ps->grounded) return;   /* airborne: no stepping (the JUMPING step rule is not ported) */

    float down_o[3], down_v[3];
    memcpy(down_o, ps->origin, 12);
    memcpy(down_v, ps->velocity, 12);
    float flat0 = down_o[0] - start_o[0], flat1 = down_o[1] - start_o[1];
    if (bumped || (pml->ground_plane && pml->ground_trace.normal[2] < 0.9f)) {
        float up[3] = { start_o[0], start_o[1], step_size + 1.0f + start_o[2] };
        ClpTrace t;
        trace_body(c, &t, start_o, up);
        step_amount = (step_size + 1.0f) * t.fraction - 1.0f;
        if (step_amount >= 1.0f) {
            ps->origin[0] = up[0]; ps->origin[1] = up[1]; ps->origin[2] = step_amount + start_o[2];
            memcpy(ps->velocity, start_v, 12);
            slide_move(c, ps, pml, gravity);
        } else step_amount = 0.0f;
    }
    if (had_ground || step_amount != 0.0f) {
        float o[3], down[3];
        memcpy(o, ps->origin, 12);
        down[0] = o[0]; down[1] = o[1]; down[2] = o[2] - step_amount;
        if (had_ground) down[2] -= 9.0f;
        ClpTrace t;
        trace_body(c, &t, o, down);
        if (t.fraction >= 1.0f) {
            if (step_amount != 0.0f) ps->origin[2] -= step_amount;
        } else {
            if (!t.walkable && t.normal[2] < 0.3f) { memcpy(ps->origin, down_o, 12); memcpy(ps->velocity, down_v, 12); return; }
            lerp3(ps->origin, o, down, t.fraction);
            project_velocity(ps->velocity, ps->velocity, t.normal);
        }
    }
    float sd0 = ps->origin[0] - start_o[0], sd1 = ps->origin[1] - start_o[1];
    float along_step = sd0 * start_v[0] + sd1 * start_v[1];
    float along_flat = start_v[1] * flat1 + start_v[0] * flat0;
    if (along_step <= along_flat + EQUAL_EPS) {
        memcpy(ps->origin, down_o, 12);
        memcpy(ps->velocity, down_v, 12);
        if (had_ground) {
            float o[3], down[3];
            memcpy(o, ps->origin, 12);
            down[0] = o[0]; down[1] = o[1]; down[2] = o[2] - 9.0f;
            ClpTrace t;
            trace_body(c, &t, o, down);
            if (t.fraction < 1.0f) {
                lerp3(ps->origin, o, down, t.fraction);
                clip_velocity(ps->velocity, ps->velocity, t.normal);
            }
        }
    }
}

static void ground_trace(const Clp *c, PmState *ps, Pml *pml)
{
    float start[3] = { ps->origin[0], ps->origin[1], ps->origin[2] + 0.25f };
    float point[3] = { ps->origin[0], ps->origin[1], ps->origin[2] - 0.25f };
    ClpTrace t;
    trace_body(c, &t, start, point);
    pml->ground_trace = t;
    if (t.all_solid) {   /* PM_CorrectAllSolid is not ported: treat as airborne */
        ps->grounded = 0; pml->ground_plane = 0; pml->walking = 0;
        return;
    }
    if (t.start_solid) {
        start[2] = ps->origin[2] - EQUAL_EPS;
        trace_body(c, &t, start, point);
        if (t.start_solid) { ps->grounded = 0; pml->ground_plane = 0; pml->walking = 0; return; }
        pml->ground_trace = t;
    }
    if (t.fraction == 1.0f) {   /* PM_GroundTraceMissed */
        ps->grounded = 0; pml->ground_plane = 0; pml->walking = 0;
        return;
    }
    if (ps->velocity[2] <= 0.0f || dot3(ps->velocity, t.normal) <= 10.0f) {
        if (t.walkable) { pml->ground_plane = 1; pml->walking = 1; ps->grounded = 1; }
        else { ps->grounded = 0; pml->ground_plane = 1; pml->walking = 0; }
    } else {
        ps->grounded = 0; pml->ground_plane = 0; pml->walking = 0;
    }
}

static float cmd_scale_walk(const PmState *ps, const PmCmd *cmd)
{
    int f = cmd->forward, r = cmd->right;
    float total = sqrtf((float)(r * r + f * f));
    float fmove = f >= 0 ? fabsf((float)f) : fabsf(0.7f * (float)f);   /* player_backSpeedScale */
    float smove = fabsf(0.8f * (float)r);                                /* player_strafeSpeedScale */
    float biggest = fmove - smove < 0.0f ? smove : fmove;
    if (biggest == 0.0f) return 0.0f;
    return SPEED * biggest / (total * 127.0f) * (ps->sprinting ? 1.5f : 1.0f) * (ps->prone ? 0.15f : (ps->crouched ? 0.65f : 1.0f))
           * (cmd->speed_scale > 0.0f ? cmd->speed_scale : 1.0f);
}

static void norm2(float *v)
{
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l != 0.0f) for (int i = 0; i < 3; i++) v[i] *= 1.0f / l;
}

/* wishvel from the command, split into direction and (scaled) speed. */
static void wish(Pml *pml, const PmCmd *cmd, float s, float wishdir[3], float *wishspeed)
{
    pml->forward[2] = 0.0f; pml->right[2] = 0.0f;
    norm2(pml->forward); norm2(pml->right);
    float fmove = (float)cmd->forward, smove = (float)cmd->right;
    float wv[3] = { fmove * pml->forward[0] + smove * pml->right[0], fmove * pml->forward[1] + smove * pml->right[1], 0.0f };
    float l = len3(wv);
    for (int i = 0; i < 3; i++) wishdir[i] = l == 0.0f ? wv[i] : wv[i] * (1.0f / l);
    *wishspeed = l * s;
}

static void air_move(const Clp *c, PmState *ps, Pml *pml, const PmCmd *cmd)
{
    friction(ps, pml);
    float cs = 0.0f;
    {
        int f = cmd->forward, r = cmd->right;
        int mx = abs(f) > abs(r) ? abs(f) : abs(r);
        if (mx) cs = SPEED * (float)mx / (sqrtf((float)(r * r + f * f)) * 127.0f);
    }
    float wd[3], ws;
    wish(pml, cmd, cs, wd, &ws);
    accelerate(ps, pml, wd, ws, ACCEL_AIR);
    if (pml->ground_plane) clip_velocity(ps->velocity, ps->velocity, pml->ground_trace.normal);
    step_slide_move(c, ps, pml, 1);
}

static void walk_move(const Clp *c, PmState *ps, Pml *pml, const PmCmd *cmd_in)
{
    PmCmd cmd_s = *cmd_in;
    const PmCmd *cmd = &cmd_s;
    if (ps->sprinting) cmd_s.right = (int8_t)((double)cmd_s.right * 0.667);   /* player_sprintStrafeSpeedScale */
    /* Jump_Check */
    if (cmd->server_time - ps->jump_time >= 500 && cmd->jump && !ps->jump_held && !ps->crouched) {
        float v2 = (JUMP_HEIGHT + JUMP_HEIGHT) * GRAVITY;
        pml->ground_plane = 0; pml->walking = 0; ps->grounded = 0;
        ps->jump_time = cmd->server_time;
        ps->velocity[2] = sqrtf(v2);
        air_move(c, ps, pml, cmd);
        return;
    }
    /* Landing: PM_CrashLand is not ported, so drop the fall speed against the ground plane here. Without this the slope
     * projection below turns a vertical fall speed into horizontal speed (a 290 u/s fall gave 260 u/s on touchdown). */
    if (ps->velocity[2] < 0.0f) clip_velocity(ps->velocity, ps->velocity, pml->ground_trace.normal);
    friction(ps, pml);
    float s = cmd_scale_walk(ps, cmd);
    float wd[3], ws;
    wish(pml, cmd, s, wd, &ws);
    project_velocity(wd, wd, pml->ground_trace.normal);
    accelerate(ps, pml, wd, ws, ps->crouched ? 12.0f : ACCEL_WALK);
    project_velocity(ps->velocity, ps->velocity, pml->ground_trace.normal);
    if (ps->velocity[0] != 0.0f || ps->velocity[1] != 0.0f) step_slide_move(c, ps, pml, 0);
}

#define SPRINT_MAX_MS 4000          /* player_sprintTime 4 s */
#define SPRINT_MIN_MS 1000          /* player_sprintMinTime */
#define SPRINT_FORWARD_MIN 105      /* player_sprintForwardMinimum */

static int can_stand(const Clp *c, const PmState *ps)
{
    if (!ps->crouched && !ps->prone) return 1;
    float saved = k_maxs[2];
    k_maxs[2] = 70.0f;
    ClpTrace st;
    trace_body(c, &st, ps->origin, ps->origin);
    k_maxs[2] = saved;
    return !st.all_solid;
}

/* ---- prone (prone.rs BG_CheckProne) ---- */
static void tr_box(const Clp *c, ClpTrace *t, const float *s, const float *e, const float *mn, const float *mx)
{
    clp_box_trace(c, t, s, e, mn, mx, CLP_MASK_PLAYERSOLID);
}

static float wrap_pitch(float p) { float t = p * 0.0027777778f; return (t - floorf(t + 0.5f)) * 360.0f; }
static float angle_delta(float a, float b) { float t = (a - b) * 0.0027777778f; return (t - floorf(t + 0.5f)) * 360.0f; }

static float vec_to_pitch(const float *v)
{
    if (v[1] == 0.0f && v[0] == 0.0f) return -v[2] < 0.0f ? 270.0f : 90.0f;
    const double flat = sqrt((double)(v[1] * v[1] + v[0] * v[0]));
    float pitch = (float)(atan2((double)v[2], flat) * -57.29577951308232);
    return pitch + (pitch < 0.0f ? 360.0f : 0.0f);
}

/* Does a prone body of this size fit at pos facing yaw? Same sequence of traces as the original; the pitches are only used for the
 * accept/reject test here. */
static int check_prone(const Clp *c, const float *pos, float size, float height, float yaw, int already_prone, int on_ground,
                       int ground_walkable, float feet_dist)
{
    ClpTrace t;
    if (!already_prone) {
        const float mn[3] = { -size, -size, 0.0f }, mx[3] = { size, size, height };
        const float end[3] = { pos[0], pos[1], pos[2] + 10.0f };
        tr_box(c, &t, pos, end, mn, mx);
        if (t.all_solid) return 0;
    }
    if (on_ground && !ground_walkable) return 0;
    const float mn6[3] = { -6.0f, -6.0f, -6.0f }, mx6[3] = { 6.0f, 6.0f, 6.0f };
    const float yr = (yaw - 180.0f) * 0.017453292519943295f;
    float forward[3] = { cosf(yr), sinf(yr), 0.0f };
    const float trace_height = height - 6.0f, reach = feet_dist - 6.0f;
    float start[3] = { pos[0], pos[1], pos[2] + trace_height }, end[3];
    mad3(end, start, reach, forward);
    tr_box(c, &t, start, end, mn6, mx6);
    int first_hit = 0;
    float first_dist = feet_dist;
    if (t.fraction < 1.0f) {
        if (!on_ground) return 0;
        first_hit = 1;
        first_dist = reach * t.fraction + 6.0f;
        if (first_dist < size + 2.0f) return 0;
        if (first_dist < trace_height * 0.7f + 18.0f) {
            first_hit = 0;
            end[2] += 22.0f;
            float d[3] = { end[0] - start[0], end[1] - start[1], end[2] - start[2] };
            float len = len3(d);
            const float inv = 1.0f / (len > 0.0f ? len : 1.0f);
            for (int i = 0; i < 3; i++) forward[i] = d[i] * inv;
            tr_box(c, &t, start, end, mn6, mx6);
            if (t.fraction < 1.0f) {
                first_hit = 1;
                first_dist = t.fraction * len + 6.0f;
                if (first_dist < trace_height * 0.7f + 18.0f) return 0;
            } else first_dist = feet_dist;
        }
    }
    float feet_pos[3];
    lerp3(feet_pos, start, end, t.fraction);
    do {   /* the original's 'fail block: break = fall out to the airborne fallback */
        mad3(start, pos, 18.0f, forward);
        start[2] += trace_height;
        const float probe = size * 2.5f + trace_height - 6.0f;
        end[0] = start[0]; end[1] = start[1]; end[2] = start[2] - probe;
        tr_box(c, &t, start, end, mn6, mx6);
        if (t.fraction == 1.0f) break;
        if (!t.walkable) return 0;
        const float waist_dist = probe * t.fraction + 6.0f;
        float waist_pos[3];
        lerp3(waist_pos, start, end, t.fraction);
        waist_pos[2] -= 6.0f;
        if (first_hit) {
            if (waist_dist * -0.75f > first_dist - waist_dist) break;
            float delta[3] = { feet_pos[0] - waist_pos[0], feet_pos[1] - waist_pos[1], feet_pos[2] - waist_pos[2] };
            mad3(delta, delta, 6.0f, forward);
            delta[2] += 6.0f;
            { float l = len3(delta), inv = 1.0f / (l > 0.0f ? l : 1.0f); for (int i = 0; i < 3; i++) delta[i] *= inv; }
            mad3(end, start, reach - 18.0f, delta);
            end[0] = (reach * forward[0] + pos[0] + end[0]) * 0.5f;
            end[1] = (reach * forward[1] + pos[1] + end[1]) * 0.5f;
            tr_box(c, &t, start, end, mn6, mx6);
            if (t.fraction < 1.0f) {
                float s2[3];
                lerp3(s2, start, end, t.fraction);
                memcpy(start, s2, 12);
                start[2] += 18.0f; end[2] += 18.0f;
                tr_box(c, &t, start, end, mn6, mx6);
                if (t.fraction < 1.0f) break;
            }
            lerp3(feet_pos, start, end, t.fraction);
        }
        const float drop = (feet_pos[2] - waist_pos[2]) + (feet_pos[2] - waist_pos[2]) + size;
        memcpy(start, feet_pos, 12);
        end[0] = feet_pos[0]; end[1] = feet_pos[1]; end[2] = feet_pos[2] - drop;
        tr_box(c, &t, start, end, mn6, mx6);
        if (t.fraction == 1.0f) break;
        if (!t.walkable) return 0;
        lerp3(feet_pos, start, end, t.fraction);
        feet_pos[2] -= 6.0f;
        float d1[3] = { pos[0] - waist_pos[0], pos[1] - waist_pos[1], pos[2] - waist_pos[2] };
        float d2[3] = { waist_pos[0] - feet_pos[0], waist_pos[1] - feet_pos[1], waist_pos[2] - feet_pos[2] };
        const float torso = wrap_pitch(vec_to_pitch(d1)), waist = wrap_pitch(vec_to_pitch(d2));
        const float diff = angle_delta(torso, waist);
        int success = diff >= -50.0f && diff <= 70.0f;
        const float zero[3] = { 0, 0, 0 };
        const float s5[3] = { pos[0], pos[1], pos[2] + 5.0f }, w5[3] = { waist_pos[0], waist_pos[1], waist_pos[2] + 5.0f },
                    f5[3] = { feet_pos[0], feet_pos[1], feet_pos[2] + 5.0f };
        tr_box(c, &t, s5, w5, zero, zero); success &= t.fraction >= 1.0f;
        tr_box(c, &t, w5, f5, zero, zero); success &= t.fraction >= 1.0f;
        if (success) return 1;
    } while (0);
    if (on_ground) return 0;
    return 1;   /* airborne: nothing to conform to */
}

/* PlayerProneAllowed (standing or crouched player). */
static int prone_allowed(const Clp *c, const PmState *ps, float yaw_deg)
{
    if (ps->prone) return 1;
    if (!ps->grounded) return 0;
    return check_prone(c, ps->origin, 15.0f, 30.0f, yaw_deg, 0, 1, 1, 50.0f);
}

static void sprint_end(PmState *ps, const PmCmd *cmd)
{
    if (!ps->sprinting) return;
    ps->sprint_delay = 0;
    ps->sprint_end = cmd->server_time;
    ps->sprinting = 0;
    if (cmd->sprint) ps->sprint_up_required = 1;
}

/* PM_UpdateSprint (sprint.rs). */
static void sprint_update(const Clp *c, PmState *ps, const PmCmd *cmd)
{
    const int32_t time = cmd->server_time;
    if (ps->sprint_up_required && !cmd->sprint) ps->sprint_up_required = 0;
    if (ps->sprinting) {
        if (time - ps->sprint_start >= ps->sprint_start_max) { sprint_end(ps, cmd); ps->sprint_delay = 1; return; }
        if (cmd->forward <= SPRINT_FORWARD_MIN || cmd->jump || cmd->crouch || cmd->prone) { sprint_end(ps, cmd); return; }
        if (!ps->prev_sprint && cmd->sprint) { sprint_end(ps, cmd); ps->sprint_up_required = 1; }
    } else if ((!ps->sprint_delay || 0 <= time - ps->sprint_end) && cmd->sprint && !ps->sprint_up_required &&
               cmd->forward > SPRINT_FORWARD_MIN && !cmd->jump && can_stand(c, ps)) {
        int32_t left;
        if (ps->sprint_start != 0) {
            if (ps->sprint_start <= ps->sprint_end) left = time + ps->sprint_start_max - (ps->sprint_end - ps->sprint_start) - ps->sprint_end;
            else left = ps->sprint_start_max - (time - ps->sprint_start);
        } else left = ps->sprint_max ? ps->sprint_max : SPRINT_MAX_MS;
        if (left < 0) left = 0;
        if (left > (ps->sprint_max ? ps->sprint_max : SPRINT_MAX_MS)) left = ps->sprint_max ? ps->sprint_max : SPRINT_MAX_MS;
        if (SPRINT_MIN_MS < left) { ps->sprint_start_max = left; ps->sprint_start = time; ps->sprinting = 1; }
    }
}

static void single(const Clp *c, PmState *ps, const PmCmd *cmd, int msec)
{
    Pml pml;
    memset(&pml, 0, sizeof pml);
    clp_trace_init(&pml.ground_trace);
    pml.frametime = (float)((double)msec * (double)EQUAL_EPS);
    float prev_o[3];
    memcpy(prev_o, ps->origin, 12);
    ps->command_time = cmd->server_time;
    float yaw = cmd->yaw_deg * 0.017453292519943295f;
    pml.forward[0] = cosf(yaw); pml.forward[1] = sinf(yaw);
    /* PM_CheckDuck (crouch only): holding crouch ducks; releasing stands up unless the standing hull would be stuck. */
    sprint_update(c, ps, cmd);
    if (ps->sprinting) {
        ps->crouched = 0;   /* PM_CheckDuck: sprinting forces the standing stance */
        ps->prone = 0;
    } else {
        /* stance_request (duck.rs): the hull starts at the standing size, a request is refused when the new hull would be stuck. */
        ClpTrace st;
        k_maxs[2] = 70.0f;
        if (!cmd->prone) {
            if (cmd->crouch) {
                if (ps->prone) {
                    k_maxs[2] = 50.0f;
                    trace_body(c, &st, ps->origin, ps->origin);
                    if (!st.all_solid) { ps->prone = 0; ps->crouched = 1; }
                } else ps->crouched = 1;
            } else if (ps->prone) {
                trace_body(c, &st, ps->origin, ps->origin);
                if (st.all_solid) {
                    k_maxs[2] = 50.0f;
                    trace_body(c, &st, ps->origin, ps->origin);
                    if (!st.all_solid) { ps->prone = 0; ps->crouched = 1; }
                } else { ps->prone = 0; ps->crouched = 0; }
            } else if (ps->crouched) {
                trace_body(c, &st, ps->origin, ps->origin);
                if (!st.all_solid) ps->crouched = 0;
            }
        } else if (prone_allowed(c, ps, cmd->yaw_deg)) {
            ps->prone = 1; ps->crouched = 0;
        }
    }
    k_maxs[2] = ps->prone ? 30.0f : (ps->crouched ? 50.0f : 70.0f);
    pml.right[0] = sinf(yaw);   pml.right[1] = -cosf(yaw);   /* angle_vectors with pitch 0: right = forward rotated -90 degrees */

    ground_trace(c, ps, &pml);
    if (pml.walking) walk_move(c, ps, &pml, cmd);
    else air_move(c, ps, &pml, cmd);
    ground_trace(c, ps, &pml);

    /* If the move got much less far than the velocity says, trust the position. */
    float moved[3] = { ps->origin[0] - prev_o[0], ps->origin[1] - prev_o[1], ps->origin[2] - prev_o[2] };
    float real_sq = dot3(moved, moved) / (pml.frametime * pml.frametime), supposed_sq = dot3(ps->velocity, ps->velocity);
    if (real_sq < supposed_sq * 0.25f) for (int i = 0; i < 3; i++) ps->velocity[i] = moved[i] * (1.0f / pml.frametime);
    float blend = pml.frametime;
    ps->old_velocity[0] += blend * (ps->velocity[0] - ps->old_velocity[0]);
    ps->old_velocity[1] += blend * (ps->velocity[1] - ps->old_velocity[1]);
    for (int i = 0; i < 3; i++) ps->velocity[i] = (float)lrintf(ps->velocity[i]);   /* snap_vector */
}

float pm_stand_eye(const PmState *ps) { return ps->prone ? 11.0f : (ps->crouched ? 40.0f : 60.0f); }

void pm_stand_init(PmState *ps, const float origin[3], int32_t time_ms)
{
    memset(ps, 0, sizeof *ps);
    memcpy(ps->origin, origin, 12);
    ps->command_time = time_ms;
    ps->jump_time = time_ms - 1000;
}

void pm_stand_run(const Clp *clp, PmState *ps, const PmCmd *cmd_in)
{
    PmCmd cmd = *cmd_in;
    int32_t final_time = cmd.server_time;
    if (final_time < ps->command_time) return;
    if (final_time > ps->command_time + 1000) ps->command_time = final_time - 1000;
    while (ps->command_time != final_time) {
        int msec = final_time - ps->command_time;
        if (msec > MAX_STEP_MSEC) msec = MAX_STEP_MSEC;
        cmd.server_time = ps->command_time + msec;
        single(clp, ps, &cmd, msec);
        ps->jump_held = cmd.jump;
        ps->prev_sprint = cmd.sprint;
    }
}
