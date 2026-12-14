/* Development-only, one window per boot. SPDX-License-Identifier: GPL-3.0-only */
#ifdef COD4PS2_DEV
#include "debug/bench.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "debug/frame_stats.h"
#include "core/crc32.h"
#include "debug/perf.h"
#include "filesystem/fs.h"
#include "renderer/fx.h"
#include "renderer/vu1.h"
#include "renderer/vu1_world.h"

static FrameStats frames;
static unsigned warmup, length, elapsed;
static char mode[12];
static int turn, recording, replay;
#define MAX_POSES 16u
typedef struct {
    Camera camera;
    float fov;
    uint32_t count;
    PlayerPose poses[MAX_POSES];
    uint8_t hidden[MAX_POSES], skip[MAX_POSES];
} RenderFrame;
typedef struct {
    char magic[8], map[40];
    uint32_t stride, warmup, count, crc;
} ReplayHeader;
static ReplayHeader header;
static RenderFrame *tape;
static unsigned captured;

/* Native little-endian 32-bit values, in the order read by bench_trace.py.
 * Samples stay in RAM until the last flip. */
typedef struct {
    uint32_t interval, work, logic, receive, predict, world, clip, traces, players;
    uint32_t held, next, extra, tris, player_tris, candidates;
} TimingRow;
static TimingRow *timeline;
static unsigned holds, enters, exits, extra_waits, slow_free;

static BenchStress stress;
static int stressed;
#define STRESS_MAX 64u
static PlayerPose stress_pose[STRESS_MAX];
static float stress_side[STRESS_MAX][2], stress_at[16][3];
static int stress_placed;

const BenchStress *bench_stress(void) { return stressed ? &stress : NULL; }
unsigned bench_stress_frame(void) { return elapsed; }

/* A point `ahead` and `side` (CoD4 units) of the camera, on the floor there when the collision data has one. */
static void stress_floor(const Camera *cam, const Clp *clp, float ahead, float side, float out[3])
{
    const float fx = sinf(cam->yaw), fy = cosf(cam->yaw);
    const float eye[3] = { cam->x / 0.0254f, cam->z / 0.0254f, cam->y / 0.0254f };
    out[0] = eye[0] + fx * ahead + fy * side;
    out[1] = eye[1] + fy * ahead - fx * side;
    out[2] = eye[2] - 60.0f;
    static const float zero[3] = { 0.0f, 0.0f, 0.0f };
    const float top[3] = { out[0], out[1], eye[2] + 16.0f }, low[3] = { out[0], out[1], eye[2] - 400.0f };
    ClpTrace t;
    clp_box_trace(clp, &t, top, low, zero, zero, CLP_MASK_PLAYERSOLID);
    if (!t.start_solid && t.fraction < 1.0f) out[2] = top[2] + (low[2] - top[2]) * t.fraction;
}

/* The camera of the first call fixes the places, so a turn run looks around a crowd that stays where it is. */
static void stress_place(const Camera *cam, const Clp *clp)
{
    for (unsigned i = 0; i < stress.players; i++) {
        PlayerPose *p = &stress_pose[i];
        const float ahead = 180.0f + 1360.0f * (float)i / (float)(stress.players > 1u ? stress.players - 1u : 1u);
        const float side = ahead * 0.45f * sinf((float)i * 2.39996f);
        stress_floor(cam, clp, ahead, side, p->origin);
        p->yaw = atan2f(cam->z / 0.0254f - p->origin[1], cam->x / 0.0254f - p->origin[0]) * 57.29578f;
        p->axis = (int)(i & 1u);
        p->stance = i % 9u == 7u ? PLAYER_PRONE : i % 5u == 3u ? PLAYER_CROUCH : PLAYER_STAND;
        p->moving = i % 3u != 0u;
        p->fall = 1.0f;
        stress_side[i][0] = cosf(cam->yaw);
        stress_side[i][1] = -sinf(cam->yaw);
    }
    for (unsigned i = 0; i < 16u; i++) {   /* 0..7 smoke clouds, 8..15 blasts */
        const float ahead = i < 8u ? 260.0f + 170.0f * (float)i : 350.0f + 130.0f * (float)(i - 8u);
        stress_floor(cam, clp, ahead, ahead * 0.3f * sinf((float)i * 2.39996f + 1.0f), stress_at[i]);
    }
    stress_placed = 1;
}

unsigned bench_stress_players(const Camera *cam, const Clp *clp, PlayerPose *pose, uint16_t *ids, uint8_t *alive)
{
    if (!stressed) return 0;
    if (!stress_placed) stress_place(cam, clp);
    for (unsigned i = 0; i < stress.players; i++) {
        PlayerPose *p = &pose[i];
        *p = stress_pose[i];
        if (p->moving) {   /* a short walk to and fro: the sight lines change every frame, as in a match */
            const float s = 40.0f * sinf((float)elapsed * 0.08f + (float)i);
            p->origin[0] += stress_side[i][0] * s;
            p->origin[1] += stress_side[i][1] * s;
        }
        const float ph = (float)elapsed * 0.07f + (float)i * 0.13f;
        p->phase = ph - floorf(ph);
        p->firing = i < stress.firing && ((elapsed + i) & 1u);
        ids[i] = (uint16_t)(i + 1u);
        alive[i] = 1;
    }
    return stress.players;
}

void bench_stress_fx(GSGLOBAL *gs, const Camera *cam)
{
    if (!stressed || !stress_placed) return;
    const uint32_t now = 100000u;   /* effect ages come from the frame number, not from the clock */
    fx_clear();
    for (unsigned i = 0; i < stress.smokes; i++) fx_add(FX_SMOKE, i + 1u, stress_at[i], now, 4000u + (elapsed * 33u + i * 900u) % 8000u);
    for (unsigned i = 0; i < stress.blasts; i++) fx_add(FX_FRAG, 100u + i, stress_at[8u + i], now, (elapsed * 33u + i * 400u) % 1700u);
    fx_draw(gs, cam, now);
}

static void load_stress(Arena *scratch)
{
    const size_t mark = arena_mark(scratch);
    void *data;
    BenchStress s;
    if (fs_read_file("cod4ps2/stress.txt", scratch, &data) > 0) {
        if (sscanf(data, "%u %u %u %u %u", &s.players, &s.firing, &s.smokes, &s.blasts, &s.weapon) == 5 &&
            s.players <= STRESS_MAX && s.firing <= s.players && s.smokes <= 8 && s.blasts <= 8 && s.weapon < 256) {
            stress = s;
            stressed = 1;
            printf("bench: stress %u players (%u firing), %u smoke, %u blasts, weapon %u\n", s.players, s.firing, s.smokes, s.blasts, s.weapon);
        } else printf("bench: invalid stress.txt\n");
    }
    arena_reset_to(scratch, mark);
}

void bench_cancel(void)
{
    stressed = 0;
    if (length) printf("bench: capture cancelled\n");
    length = 0;
    replay = recording = 0;
    tape = NULL;
    timeline = NULL;
}

int bench_replaying(void) { return replay && length; }
int bench_replay_end(void) { return replay && !length && frames.n != 0; }

void bench_capture(const Camera *cam, float fov, const PlayerPose *pose, unsigned np,
                   const uint16_t *ids, const uint8_t *hidden, const uint8_t *skip, int alive)
{
    if (!recording || !length || (!elapsed && !alive)) return;
    if (np > MAX_POSES || elapsed >= warmup + length) { bench_cancel(); return; }
    RenderFrame *f = &tape[elapsed];
    f->camera = *cam;
    f->fov = fov;
    f->count = np;
    for (unsigned i = 0; i < np; i++) {
        f->poses[i] = pose[i];
        f->hidden[i] = hidden[ids[i] & 1023u];
        f->skip[i] = skip[i];
    }
    captured = elapsed + 1;
}

void bench_restore(Camera *cam, PlayerPose *pose, unsigned *np, uint16_t *ids,
                   uint8_t *alive, uint8_t *hidden, uint8_t *skip)
{
    const RenderFrame *f = &tape[elapsed];
    *cam = f->camera;
    scene_set_fov(f->fov);
    *np = f->count;
    for (unsigned i = 0; i < *np; i++) {
        pose[i] = f->poses[i];
        ids[i] = (uint16_t)i;
        alive[i] = pose[i].stance != PLAYER_DEAD;
        hidden[i] = f->hidden[i];
        skip[i] = f->skip[i];
    }
}

static int valid_frame(const RenderFrame *f)
{
    if (f->count > MAX_POSES || !(f->fov >= 5 && f->fov <= 90) ||
        !(fabsf(f->camera.x) <= 100000 && fabsf(f->camera.y) <= 100000 &&
          fabsf(f->camera.z) <= 100000 && fabsf(f->camera.yaw) <= 100000 &&
          fabsf(f->camera.pitch) <= 100000)) return 0;
    for (unsigned i = 0; i < f->count; i++) {
        const PlayerPose *p = &f->poses[i];
        if ((unsigned)p->stance > PLAYER_DEAD || (unsigned)p->axis > 1 ||
            (unsigned)p->moving > 1 || (unsigned)p->firing > 1 || f->skip[i] > 1 || f->hidden[i] > 1 ||
            !(p->phase >= 0 && p->phase <= 1 && p->fall >= 0 && p->fall <= 1 &&
              fabsf(p->yaw) <= 100000)) return 0;
        for (int j = 0; j < 3; j++) if (!(fabsf(p->origin[j]) <= 1000000)) return 0;
    }
    return 1;
}

static int load_tape(const char *map)
{
    char path[160];
    snprintf(path, sizeof path, "%scod4ps2/render.bin", fs_root());
    FILE *in = fopen(path, "rb");
    if (!in) return 0;
    const unsigned n = warmup + length;
    const int ok = fread(&header, sizeof header, 1, in) == 1 &&
        !memcmp(header.magic, "C4VIEW01", 8) && !strncmp(header.map, map, sizeof header.map) &&
        header.stride == sizeof(*tape) && header.warmup == warmup && header.count == length &&
        fread(tape, sizeof(*tape), n, in) == n && fgetc(in) == EOF && !ferror(in);
    fclose(in);
    if (!ok || crc32_update(0, tape, n * sizeof(*tape)) != header.crc) return 0;
    for (unsigned i = 0; i < n; i++) if (!valid_frame(&tape[i])) return 0;
    return 1;
}

static int save_binary(const char *name, const void *prefix, size_t size, const void *data, size_t bytes)
{
    char path[160];
    snprintf(path, sizeof path, "%scod4ps2/%s", fs_root(), name);
    FILE *file = fopen(path, "wb");
    if (!file) return 0;
    int ok = (!size || fwrite(prefix, 1, size, file) == size) && fwrite(data, 1, bytes, file) == bytes;
    return fclose(file) == 0 && ok;
}
static uint32_t turn_hash = 2166136261u;
static uint32_t draw_hash = 2166136261u;

/* Include frame boundaries and submitted workload below. Allow the number
 * of EE transforms to change while checking the order of surviving faces. */
void bench_clip_candidate(uint32_t batch, unsigned tri, unsigned mask)
{
    if ((!turn && !replay) || elapsed < warmup || !length) return;
    draw_hash = (draw_hash ^ batch) * 16777619u;
    draw_hash = (draw_hash ^ tri) * 16777619u;
    draw_hash = (draw_hash ^ mask) * 16777619u;
}
static uint32_t previous, first;
static uint64_t sums[PERF_N], work, waits[4], tags, payload, chains, vertices, states;
static uint64_t runs, batches, triangles, seen, rejected;
static unsigned max_tags, max_blocks;
static uint64_t near_tests, side_tests, unbounded, clip_tests, clip_saved;

int bench_active(void) { return length != 0; }
int bench_fixed(void) { return length && (turn || replay || !strcmp(mode, "fixed")); }

/* Derive each angle from the original pose and sample index. Elapsed wall
 * time must not change which geometry an A/B pair visits. */
void bench_turn(float *yaw, float *pitch)
{
    if (!turn || !length || elapsed < warmup) return;
    const float phase = (float)(elapsed - warmup) * (6.283185307f / length);
    *yaw -= 2.0f * phase;
    *pitch = fmaxf(-1.48353f, fminf(1.48353f, *pitch + 1.3962634f * sinf(phase)));
}

void bench_init(Arena *scratch, int have_pose, const char *map)
{
    size_t mark = arena_mark(scratch);
    void *data;
    if (fs_read_file("cod4ps2/bench.txt", scratch, &data) > 0) {
        unsigned n;
        if (sscanf(data, "%11s %u %u", mode, &warmup, &n) == 3 &&
            warmup >= 1 && warmup <= 3600 && n >= 1 && n <= FRAME_SAMPLES &&
            (have_pose ? (!strcmp(mode, "fixed") || !strcmp(mode, "adaptive") || !strcmp(mode, "turn") || !strcmp(mode, "replay"))
                       : (!strcmp(mode, "live") || !strcmp(mode, "record")))) {
            recording = !strcmp(mode, "record");
            replay = !strcmp(mode, "replay");
            turn = !strcmp(mode, "turn");
            length = n;
            printf("bench: %s warmup %u samples %u\n", mode, warmup, n);
        } else printf("bench: invalid mode, duration or view.txt\n");
    }
    arena_reset_to(scratch, mark);
    if (!length) return;
    if (have_pose && !replay) load_stress(scratch);
    Arena *arena = mem_arena(ARENA_MAP);
    const size_t bytes = (recording || replay) ? (warmup + length) * sizeof(*tape) : 0;
    if (bytes + length * sizeof(*timeline) + 128u > arena->size - arena->used) {
        printf("bench: insufficient map space\n");
        bench_cancel();
        return;
    }
    timeline = arena_alloc(arena, length * sizeof(*timeline), 64);
    if (!timeline) { bench_cancel(); return; }
    if (!bytes) return;
    tape = arena_alloc(arena, bytes, 64);
    if (!tape || (replay && !load_tape(map))) {
        printf("bench: missing or invalid render.bin\n");
        bench_cancel();
        return;
    }
    if (recording) {
        memset(tape, 0, bytes);
        memcpy(header.magic, "C4VIEW01", 8);
        snprintf(header.map, sizeof header.map, "%s", map);
        header.stride = sizeof(*tape);
        header.warmup = warmup;
        header.count = length;
    }
}

static void report(GSGLOBAL *gs, const char *map, int program, uint32_t flip)
{
    if (recording) {
        const size_t bytes = (warmup + frames.n) * sizeof(*tape);
        header.crc = crc32_update(0, tape, bytes);
        if (!save_binary("render.bin", &header, sizeof header, tape, bytes)) {
            printf("bench: render.bin write failed\n");
            return;
        }
    }
    if (!save_binary("bench.trace", NULL, 0, timeline, frames.n * sizeof(*timeline))) {
        printf("bench: trace write failed\n");
        return;
    }
    char path[160];
    snprintf(path, sizeof path, "%scod4ps2/bench.out", fs_root());
    FILE *out = fopen(path, "w");
    if (!out) out = stdout;
    const float ms = 1000.0f / EE_HZ, avg = 1.0f / frames.n;
    frame_sort(&frames);
    fprintf(out, "map=%s mode=%s video=%s program=%d warmup=%u frames=%u start=%lu end=%lu\n",
            map, mode, gs->Mode == GS_MODE_PAL ? "PAL" : "NTSC", program, warmup, frames.n,
            (unsigned long)first, (unsigned long)flip);
    fprintf(out, "mean=%.3f p50=%.3f p95=%.3f p99=%.3f worst=%.3f low1=%.3f low01=%.3f missed=%u streak=%u f1=%u f2=%u f3=%u f4plus=%u\n",
            (float)frames.total * ms * avg, frame_percentile(&frames, 50) * ms, frame_percentile(&frames, 95) * ms,
            frame_percentile(&frames, 99) * ms, frames.cycles[frames.n - 1] * ms,
            frame_low(&frames, 100, EE_HZ), frame_low(&frames, 1000, EE_HZ), frames.missed, frames.longest,
            frames.fields[0], frames.fields[1], frames.fields[2], frames.fields[3]);
#define TIME(x) ((float)(x) * ms * avg)
    fprintf(out, "work=%.3f logic=%.3f receive=%.3f predict=%.3f sim=%.3f world=%.3f cull=%.3f sort=%.3f chain=%.3f clip=%.3f props=%.3f\n",
            TIME(work), TIME(sums[PERF_LOGIC]), TIME(sums[PERF_RECEIVE]), TIME(sums[PERF_PREDICT]), TIME(sums[PERF_SIM]),
            TIME(sums[PERF_WORLD]), TIME(sums[PERF_CULL]), TIME(sums[PERF_SORT]), TIME(sums[PERF_CHAIN]), TIME(sums[PERF_CLIP]), TIME(sums[PERF_PROPS]));
    fprintf(out, "trace=%.3f in_wait=%.3f players=%.3f body_xform=%.3f fx=%.3f gun=%.3f hud=%.3f flush=%.3f send=%.3f sync=%.3f\n",
            TIME(sums[PERF_TRACE]), TIME(sums[PERF_IN_WAIT]), TIME(sums[PERF_PLAYERS]), TIME(sums[PERF_PL_V]),
            TIME(sums[PERF_FX]), TIME(sums[PERF_GUN]), TIME(sums[PERF_HUD]), TIME(sums[PERF_FLUSH]), TIME(sums[PERF_GS_SEND]), TIME(sums[PERF_VSYNC]));
    fprintf(out, "wait_dma=%.3f wait_vif_vu=%.3f wait_gif=%.3f waits=%.2f wait_path3=%.3f\n",
            TIME(waits[0]), TIME(waits[1]), TIME(waits[2]), (float)waits[3] * avg, TIME(sums[PERF_WAIT_DMA]));
    fprintf(out, "clip_xform=%.3f clip_tri=%.3f clip_vertices=%.2f clip_outside=%.2f clip_candidates=%.2f xv_world_list=%.2f xv_world_full=%.2f\n",
            TIME(sums[PERF_CLIP_X]), TIME(sums[PERF_CLIP_T]), sums[PERF_XV] * avg,
            sums[PERF_XVIOL] * avg, sums[PERF_XTRI] * avg, sums[PERF_XV_LIST] * avg, sums[PERF_XV_FULL] * avg);
    if (stressed)
        fprintf(out, "stress=%u,%u,%u,%u,%u lines=%.2f checked=%.2f player_tris=%.0f\n", stress.players, stress.firing,
                stress.smokes, stress.blasts, stress.weapon, (float)sums[PERF_NTRACE] * avg, (float)sums[PERF_NSEEK] * avg,
                (double)(sums[PERF_PL_NT] * avg));
#undef TIME
    fprintf(out, "chains=%.2f tags=%.2f payload_qw=%.2f vertices=%.2f runs=%.2f tris=%.2f batches=%.2f states=%.2f seen=%.2f rejected=%.2f peak_tags=%u peak_blocks=%u\n",
            chains * avg, tags * avg, payload * avg, vertices * avg, runs * avg, triangles * avg, batches * avg,
            states * avg, seen * avg, rejected * avg, max_tags, max_blocks);
    /* Classification attempts include retries on chain overflow. */
    fprintf(out, "guard_near=%.2f guard_side=%.2f guard_unknown=%.2f guard_tris=%.2f guard_saved=%.2f\n",
            near_tests * avg, side_tests * avg, unbounded * avg, clip_tests * avg, clip_saved * avg);
    fprintf(out, "vram=%u ram_above_image=%u arenas=%u\n", (unsigned)gs->CurrentPointer, (unsigned)mem_heap_probe_bytes(), (unsigned)mem_arena_total());
    for (int i = 0; i < ARENA_COUNT; i++) {
        const Arena *a = mem_arena(i);
        fprintf(out, "%s_used=%u %s_peak=%u %s_fails=%u\n", a->name, (unsigned)a->used, a->name, (unsigned)a->peak, a->name, (unsigned)a->fails);
    }
    fprintf(out, "held=%u hold_on=%u hold_off=%u extra_waits=%u free_slow=%u trace_stride=%u\n",
            holds, enters, exits, extra_waits, slow_free, (unsigned)sizeof(*timeline));
    if (recording || replay) fprintf(out, "render_crc=%08lx\n", (unsigned long)header.crc);
    if (turn || replay) fprintf(out, "turn_hash=%08lx draw_hash=%08lx\n", (unsigned long)turn_hash, (unsigned long)draw_hash);
    if (out != stdout) {
        int failed = ferror(out);
        if (fclose(out) || failed) { printf("bench: write failed\n"); return; }
    }
    printf("bench: done %s\n", map);
}

void bench_flip(GSGLOBAL *gs, const char *map, uint32_t start, uint32_t flip,
                int ready, int online, int alive, int overlay, int program, unsigned held, unsigned next)
{
    if (!length) return;
    const int live = recording || !strcmp(mode, "live");
    uint32_t d[4];
    vu1_diag_take(d);
    if (live && !elapsed && (!ready || !alive || overlay)) return;
    if (!ready || live != !!online || overlay || vu1_fault() || (recording && captured != elapsed + 1)) {
        printf("bench: aborted (map, connection, overlay or VU1 fault)\n");
        bench_cancel();
        return;
    }
    if (elapsed++ < warmup) {
        first = previous = flip;
        return;
    }
    const uint32_t field = gs->Mode == GS_MODE_PAL ? 5898240u : 4920115u;
    const unsigned extra = perf_pending(PERF_EXTRA_SYNC);
    timeline[frames.n] = (TimingRow){ flip - previous, flip - start - perf_pending(PERF_VSYNC),
        perf_pending(PERF_LOGIC), perf_pending(PERF_RECEIVE), perf_pending(PERF_PREDICT),
        perf_pending(PERF_WORLD), perf_pending(PERF_CLIP), perf_pending(PERF_TRACE),
        perf_pending(PERF_PLAYERS), held, next, extra, vu1w_stat_tris(),
        perf_pending(PERF_PL_NT), perf_pending(PERF_XTRI) };
    holds += held;
    enters += !held && next;
    exits += held && !next;
    extra_waits += extra;
    slow_free += !held && flip - previous >= field + field / 2u;
    frame_record(&frames, previous, flip, field);
    previous = flip;
    work += (uint32_t)(flip - start - perf_pending(PERF_VSYNC));
    for (int i = 0; i < PERF_N; i++) sums[i] += perf_pending(i);
    for (int i = 0; i < 4; i++) waits[i] += d[i];
    const WorldTraffic *t = vu1w_traffic();
    if (turn || replay) {
        /* Per-frame counts catch differences that cancel in the means.
         * This is a workload fingerprint, not a framebuffer checksum. */
        const uint32_t counts[] = { t->vertices, vu1w_stat_chunks(), vu1w_stat_tris(),
            perf_pending(PERF_XV), perf_pending(PERF_XVIOL), perf_pending(PERF_XTRI) };
        for (unsigned i = 0; i < sizeof counts / sizeof counts[0]; i++)
            turn_hash = (turn_hash ^ counts[i]) * 16777619u;
        draw_hash = (draw_hash ^ frames.n) * 16777619u;
        draw_hash = (draw_hash ^ t->vertices) * 16777619u;
        draw_hash = (draw_hash ^ vu1w_stat_chunks()) * 16777619u;
        draw_hash = (draw_hash ^ vu1w_stat_tris()) * 16777619u;
        draw_hash = (draw_hash ^ perf_pending(PERF_XTRI)) * 16777619u;
    }
    near_tests += t->near_tests;
    side_tests += t->side_tests;
    unbounded += t->unbounded;
    clip_tests += t->clip_tests;
    clip_saved += t->clip_saved;
    tags += t->tags;
    chains += t->chains;
    payload += t->payload;
    vertices += t->vertices;
    states += t->states;
    if (t->peak_tags > max_tags) max_tags = t->peak_tags;
    if (t->peak_blocks > max_blocks) max_blocks = t->peak_blocks;
    runs += vu1w_stat_chunks();
    batches += vu1w_stat_batches();
    triangles += vu1w_stat_tris();
    seen += vu1w_stat_clusters_seen();
    rejected += vu1w_stat_clusters_culled();
    if (frames.n == length) {
        length = 0;
        report(gs, map, program, flip);
    }
}
#endif
