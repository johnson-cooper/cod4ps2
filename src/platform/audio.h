/* CoD4PS2 - weapon sounds through audsrv (SPU2 ADPCM voices). Clips are cod4ps2/snd/w<index>_{fire,reload}.adp,
 * written by cod4ps2-convert sounds. Heard are the player's own weapon
 * and blasts (explode.adp, flashbang.adp), quieter with distance, and other players' gunfire:
 * every weapon's fire clip is kept in sound memory (each different one once).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_AUDIO_H
#define COD4PS2_AUDIO_H

#include "memory/arena.h"

/* Loads the IOP sound modules. Call after net_start (which enables loading modules from EE memory). */
int audio_start(Arena *perm);

/* Uploads this weapon's clips to sound memory if they are not the loaded ones. */
void audio_select(unsigned weapon);

/* Overall effects volume, 0..10. */
void audio_set_level(int level);
void audio_fire(void);
void audio_reload(void);
/* A grenade or rocket going off (flashbang: the other clip), `percent` of full volume. */
void audio_boom(int flashbang, unsigned percent);
/* Another player's shot with this weapon: `percent` of full volume, pan -100 (left) .. 100. Only so many at once. */
void audio_shot(unsigned weapon, unsigned percent, int pan, unsigned now_ms);

#endif
