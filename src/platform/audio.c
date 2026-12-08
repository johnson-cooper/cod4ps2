/* SPDX-License-Identifier: GPL-3.0-only */
#include "platform/audio.h"

#include <audsrv.h>
#include <loadfile.h>
#include <stdio.h>
#include <string.h>

#include "audsrv_irx.h"
#include "libsd_irx.h"

#include "core/common.h"
#include "filesystem/fs.h"
#include "filesystem/loader.h"

#define CLIP_MAX KIB(64)
#define SHOT_CLIPS 40          /* different fire sounds (the stock weapons have 32) */
#define SHOT_VOICES 12         /* shots of others started within SHOT_SPAN, leaving voices for our own */
#define SHOT_SPAN 1200u

static uint8_t *g_buf[2];             /* staging for the two clips: 0 fire, 1 reload */
static audsrv_adpcm_t g_clip[2];
static int g_loaded[2], g_ok;
static unsigned g_weapon;
static LoadJob g_job[2];              /* the held weapon's clips, read in the background into g_buf */
static unsigned g_reading, g_wanted;  /* whose clips g_job holds; whether the held weapon's are still to come */
static audsrv_adpcm_t g_boom[2];      /* loaded once, below the weapon clips in sound memory */
static int g_boom_ok[2];
static unsigned g_level = 10;         /* the options menu's volume */
static audsrv_adpcm_t g_shot[SHOT_CLIPS];
static uint32_t g_shot_sum[SHOT_CLIPS];
static uint8_t g_shot_of[256];        /* weapon -> its clip + 1 */
static unsigned g_shots;
static unsigned g_started[SHOT_VOICES], g_next;

static int load_irx(const char *name, void *irx, unsigned size)
{
    int ret = 0;
    const int id = SifExecModuleBuffer(irx, size, 0, NULL, &ret);
    if (id < 0 || ret == 1) {
        printf("audio: module %s failed (id %d ret %d)\n", name, id, ret);
        return 0;
    }
    return 1;
}

/* Loaded before any of the player's own clips, which are freed and replaced above these. */
static void load_shots(void)
{
    for (unsigned w = 1; w < 256u; w++) {
        char path[48];
        snprintf(path, sizeof path, "cod4ps2/snd/w%u_fire.adp", w);
        Arena a = { "clip", g_buf[0], CLIP_MAX + 64, 0, 0, 0 };
        void *data = NULL;
        const long n = fs_read_file(path, &a, &data);
        if (n < 32 || memcmp(data, "APCM", 4) != 0) continue;
        uint32_t sum = 2166136261u;   /* FNV-1a: weapons with attachments share their sound */
        for (long i = 0; i < n; i++) sum = (sum ^ ((const uint8_t *)data)[i]) * 16777619u;
        unsigned k = 0;
        while (k < g_shots && g_shot_sum[k] != sum) k++;
        if (k == g_shots) {
            if (g_shots == SHOT_CLIPS || audsrv_load_adpcm(&g_shot[k], data, (int)n) != 0) continue;
            g_shot_sum[g_shots++] = sum;
        }
        g_shot_of[w] = (uint8_t)(k + 1u);
    }
    printf("audio: %u gunfire sounds for others' shots\n", g_shots);
}

void audio_shot(unsigned weapon, unsigned percent, int pan, unsigned now_ms)
{
    if (!g_ok || weapon >= 256u || !g_shot_of[weapon] || !percent || !g_level) return;
    if (g_started[g_next] && now_ms - g_started[g_next] < SHOT_SPAN) return;
    const int ch = audsrv_ch_play_adpcm(-1, &g_shot[g_shot_of[weapon] - 1u]);
    if (ch < 0) return;
    audsrv_adpcm_set_volume_and_pan(ch, (int)((percent > 100u ? 100u : percent) * g_level / 10u), pan < -100 ? -100 : pan > 100 ? 100 : pan);
    g_started[g_next] = now_ms ? now_ms : 1u;
    g_next = (g_next + 1u) % SHOT_VOICES;
    static unsigned said;
    if (said < 6u) { said++; printf("audio: shot of weapon %u at %u%% pan %d on channel %d\n", weapon, percent, pan, ch); }
}

int audio_start(Arena *perm)
{
    g_buf[0] = (uint8_t *)arena_alloc(perm, CLIP_MAX + 64, 64);
    g_buf[1] = (uint8_t *)arena_alloc(perm, CLIP_MAX + 64, 64);
    if (!g_buf[0] || !g_buf[1]) return 0;
    if (!load_irx("libsd", libsd_irx, size_libsd_irx) || !load_irx("audsrv", audsrv_irx, size_audsrv_irx)) return 0;
    if (audsrv_init() != 0 || audsrv_adpcm_init() != 0) {
        printf("audio: audsrv did not start\n");
        return 0;
    }
    audsrv_set_volume(MAX_VOLUME);
    for (int ch = 0; ch < 24; ch++) audsrv_adpcm_set_volume(ch, MAX_VOLUME);
    for (int k = 0; k < 2; k++) {
        Arena a = { "clip", g_buf[k], CLIP_MAX + 64, 0, 0, 0 };
        void *data = NULL;
        const long n = fs_read_file(k ? "cod4ps2/snd/flashbang.adp" : "cod4ps2/snd/explode.adp", &a, &data);
        g_boom_ok[k] = n >= 32 && memcmp(data, "APCM", 4) == 0 && audsrv_load_adpcm(&g_boom[k], data, (int)n) == 0;
    }
    load_shots();
    g_ok = 1;
    printf("audio: ready\n");
    return 1;
}

void audio_select(unsigned weapon)
{
    if (!g_ok) return;
    if (weapon != g_weapon) {
        g_weapon = weapon;
        for (int k = 1; k >= 0; k--)   /* newest first: sound memory is reclaimed from the end */
            if (g_loaded[k]) { audsrv_free_adpcm(&g_clip[k]); g_loaded[k] = 0; }
        g_wanted = weapon != 0u;
        g_job[0].cancel = g_job[1].cancel = 1;
        g_reading = 0;   /* ask afresh, even if this weapon was being read a moment ago */
    }
    if (g_job[0].state == LOAD_BUSY || g_job[1].state == LOAD_BUSY) return;   /* the buffers are still being written */
    if (!g_wanted) { g_reading = 0; return; }
    if (g_reading != g_weapon) {   /* ask for them */
        g_reading = g_weapon;
        for (int k = 0; k < 2; k++) {
            char path[48];
            snprintf(path, sizeof path, "cod4ps2/snd/w%u_%s.adp", g_weapon, k ? "reload" : "fire");
            loader_read(&g_job[k], path, g_buf[k], CLIP_MAX);
        }
        return;
    }
    /* both reads are over: into sound memory (here: audsrv is only called from the game loop) */
    g_wanted = 0;
    g_reading = 0;
    for (int k = 0; k < 2; k++) {
        const long n = g_job[k].size;
        if (g_job[k].state != LOAD_DONE || n < 32 || memcmp(g_buf[k], "APCM", 4) != 0) continue;
        memset(&g_clip[k], 0, sizeof g_clip[k]);
        const int rc = audsrv_load_adpcm(&g_clip[k], g_buf[k], (int)n);
        g_loaded[k] = rc == 0;
        if (rc != 0) printf("audio: weapon %u clip %d not loaded (%d)\n", g_weapon, k, rc);
    }
    printf("audio: weapon %u fire %d reload %d\n", g_weapon, g_loaded[0], g_loaded[1]);
}

static void play(int k)
{
    if (!g_ok || !g_loaded[k]) return;
    const int ch = audsrv_ch_play_adpcm(-1, &g_clip[k]);
    if (ch >= 0) audsrv_adpcm_set_volume(ch, MAX_VOLUME * g_level / 10u);   /* it may last have played a distant blast */
    static unsigned said[2];
    if (said[k] < 4u) { said[k]++; printf("audio: play %s on channel %d\n", k ? "reload" : "fire", ch); }
}

void audio_boom(int flashbang, unsigned percent)
{
    const int k = flashbang ? 1 : 0;
    if (!g_ok || !g_boom_ok[k] || !percent) return;
    const int ch = audsrv_ch_play_adpcm(-1, &g_boom[k]);
    if (ch >= 0) audsrv_adpcm_set_volume(ch, MAX_VOLUME * (percent > 100u ? 100u : percent) / 100u * g_level / 10u);
}

void audio_set_level(int level) { g_level = level < 0 ? 0u : level > 10 ? 10u : (unsigned)level; }
void audio_fire(void) { play(0); }
void audio_reload(void) { play(1); }
