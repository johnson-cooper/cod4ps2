/* CoD4PS2 - where a frame's EE time goes, averaged over a second or so and drawn large enough to photograph.
 * Times come from COP0 Count (hardware or emulator, whichever runs it). SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_PERF_H
#define COD4PS2_PERF_H

#include <gsKit.h>
#include <stdint.h>

enum {
    PERF_LOGIC,       /* from the start of the frame to the start of drawing: input, network, simulation */
    PERF_WORLD,       /* the whole of the world draw; the six below are parts of it */
    PERF_CULL, PERF_CHAIN, PERF_CLIP, PERF_PROPS,
    PERF_WAIT_DMA,    /* waiting for the GS packets sent before a VU1 chain */
    PERF_WAIT_VU,     /* waiting for VU1 and the GIF to finish a chain */
    PERF_FLUSH,       /* data cache write-back before a chain */
    PERF_IN_WAIT,     /* other work done while waiting for VU1: part of PERF_WORLD, listed under its own name */
    PERF_TRACE, PERF_PLAYERS, PERF_FX, PERF_GUN,
    PERF_HUD,         /* HUD, menus and this panel */
    PERF_WAIT_END,    /* waiting for the last of the world after everything else is queued */
    PERF_GS_SEND,     /* sending the last packets */
    PERF_VSYNC,       /* waiting for the screen */
    PERF_FRAME,
    PERF_CLIP_X, PERF_CLIP_T,   /* the two parts of PERF_CLIP: camera transform of the straddling batches, and their triangles */
    PERF_XV, PERF_XVIOL, PERF_XTRI,
    PERF_XV_LIST, PERF_XV_FULL,   /* counts: of PERF_XV, world vertices from cluster lists and from whole world batches */   /* counts too: vertices transformed for the clip path, those the VU1 would reject, triangles clipped */
    PERF_NTRACE, PERF_NSEEK,
    PERF_PL_V, PERF_PL_T, PERF_PL_NV, PERF_PL_NT,   /* player bodies: vertex transform and triangle loop plus send (cycles), vertices transformed, triangles tested (counts) */
    PERF_CN0, PERF_CN1, PERF_CN2, PERF_CN3,   /* counts: tree nodes, brush-list nodes, brushes and terrain trees visited by the hidden-player traces */    /* not times: line traces and players tested, in "cycles" so that the per-frame average is the count / EE_HZ * 1000 */
#ifdef COD4PS2_DEV
    PERF_RECEIVE, PERF_PREDICT, PERF_SIM, PERF_SORT, PERF_EXTRA_SYNC,
#endif
    PERF_N
};

void perf_add(int slot, uint32_t cycles);
uint32_t perf_pending(int slot);   /* what the current frame has collected so far */
void perf_frame_end(void);         /* closes a frame */
/* `no_pixels`: the title says the scene was drawn into a one-pixel window. */
void perf_set_options(int body_vu0, int clip_vu0, int cluster_cull, int trace_stagger, int mid_body, int tight);   /* shown on the first line of the timing overlay */
void perf_draw(GSGLOBAL *gs, int no_pixels, unsigned batches, unsigned tris, unsigned limit, unsigned tri_limit, unsigned left);

#endif
