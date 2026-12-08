/* CoD4PS2 - VU1 world renderer (EE side): unrolled vertex streams, per-batch constants and GS state, DMA chains.
 * Only built for the EE. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_VU1_WORLD_H
#define COD4PS2_VU1_WORLD_H

#include <stdint.h>

#include <gsKit.h>

#include "memory/arena.h"
#include "renderer/rms.h"

/* View-independent sun + ambient from a unit world-space normal (CoD4 axes, z up). */
float vu1w_static_shade(const float n[3]);

typedef struct {
    float pos[3], right[3], up[3], fwd[3];   /* camera, scene space (x right, y up, z forward at yaw 0) */
    float fx, fy, cx, cy;                    /* focal lengths and screen centre in pixels */
    float near_z, zb, za;                    /* GS depth = za + zb / cam_z */
    float guard_px;                          /* half-size of the guard band in pixels (triangles outside are dropped by the VU) */
    float world_scale;                       /* CoD4 units -> scene metres */
} Vu1View;

typedef struct {
    uint64_t tex0, tex1, miptbp1, clamp, test, alpha, prim;   /* GS register values; prim = PRIM register value for the triangle packets */
    int zbias;
    float fade_a, fade_b;   /* vertex alpha is scaled by clamp(fade_a - fade_b * depth, 0, 1); (1, 0) = not faded */                                       /* added to the GS depth (decals) */
} Vu1Mat;

/* Builds the unrolled (3 vertices per triangle) position / UV / colour streams of every batch, with static lighting folded into the
 * vertex colours. Returns 1 on success. */
int vu1w_init(GSGLOBAL *gs, Arena *perm, const Rms *r);

/* Starts a new chain (one per pass). */
void vu1w_begin(void);
/* 1 if every triangle of the batch is certain to project inside the guard band (all bounding-box corners in front of the near plane). */
int vu1w_batch_safe(const Vu1View *v, const RmsBatch *b);
/* Appends a batch to the chain. Returns 0 when the chain is full. */
int vu1w_add_batch(const Vu1View *v, const Rms *r, uint32_t batch_index, const Vu1Mat *m);
/* Sends the chain (waits for the previous one) and waits until it has been drawn. Returns triangles submitted. */
unsigned vu1w_submit(void);

void vu1w_stats_reset(void);
unsigned vu1w_stat_tris(void);       /* triangles submitted to VU1 in the last submit */
unsigned vu1w_stat_chunks(void);
unsigned vu1w_stat_batches(void);

#endif
