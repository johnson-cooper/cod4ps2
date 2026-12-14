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
    float tx, ty, nx, ny;  /* world clusters only, visible slopes and plane lengths */
} Vu1View;

typedef struct {
    uint64_t tex0, tex1, miptbp1, clamp, test, alpha, prim;   /* GS register values; prim = PRIM register value for the triangle packets */
    int zbias;
    float fade_a, fade_b;   /* vertex alpha is scaled by clamp(fade_a - fade_b * depth, 0, 1); (1, 0) = not faded */
    uint32_t same;          /* non-zero: two batches with the same value have every field above equal (and the views the same screen
                             * and depth constants), so the second need not be compared. 0: compare. */                                       /* added to the GS depth (decals) */
} Vu1Mat;

/* Builds the unrolled (3 vertices per triangle) position / UV / colour streams of every batch, with static lighting folded into the
 * vertex colours. Returns 1 on success. */
int vu1w_init(GSGLOBAL *gs, Arena *perm, const Rms *r);

/* Starts a new chain (one per pass). */
void vu1w_begin(void);
/* 1 if every triangle of the batch is certain to project inside the guard band (all bounding-box corners in front of the near plane). */
int vu1w_batch_safe(const Vu1View *v, const RmsBatch *b);
/* The triangles of this batch the EE must clip, or NULL for the whole batch. A clustered batch's list follows its vu1w_add_batch. */
const uint16_t *vu1w_clip_tris(const Rms *r, uint32_t bi, const float m[3][3], const float t[3],
                               float lx, float ly, float gx, float gy, float near_z, unsigned *n);
int vu1w_last_batch_safe(const Vu1View *v, const RmsBatch *b);   /* after vu1w_add_batch: nothing of it for the EE to clip */
/* Appends a batch to the chain. Returns 0 when the chain is full. */
int vu1w_add_batch(const Vu1View *v, const Rms *r, uint32_t batch_index, const Vu1Mat *m);
unsigned vu1w_pending_tags(void);   /* chain entries built and not yet submitted */
/* Sends the chain after waiting for the previous one; the caller decides when to wait for this one (vu1_wait). Returns triangles
 * submitted. */
unsigned vu1w_submit(void);

/* Leaves GS state out of the chain when it equals the previous batch's. */
void vu1w_set_skip_same(int on);
/* Which microprogram the next chains upload: the first one, or the paired one. */
void vu1w_set_fast(int on);
void vu1w_set_pipe(int on);   /* with strips: the throughput-scheduled microprogram */
/* Triangle strips instead of triangle lists, from the next vu1w_init on. */
void vu1w_set_strips(int on);
/* Write the chain past the data cache. */
void vu1w_set_uncached(int on);
/* The colours built by vu1w_init for a batch: 4 bytes per vertex, 3 vertices per triangle, in index order. NULL with strips. */
const uint8_t *vu1w_colors(uint32_t batch_index);

/* Cluster culling (on by default; lossless: only clusters facing away from the eye or off the screen are left out). */
void vu1w_set_cluster_cull(int on);
int vu1w_cluster_cull(void);
unsigned vu1w_stat_clusters_culled(void);
unsigned vu1w_stat_clusters_seen(void);

void vu1w_stats_reset(void);
unsigned vu1w_stat_tris(void);       /* triangles submitted to VU1 in the last submit */
unsigned vu1w_stat_chunks(void);
unsigned vu1w_stat_batches(void);

#ifdef COD4PS2_DEV
typedef struct {
    unsigned chains, tags, payload, vertices, states, peak_tags, peak_blocks;
    unsigned near_tests, side_tests, unbounded, clip_tests, clip_saved;
} WorldTraffic;
const WorldTraffic *vu1w_traffic(void);
#endif

#endif
