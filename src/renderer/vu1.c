/* CoD4PS2 - VU1 / VIF1 plumbing. SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/vu1.h"

#include <stdio.h>
#include <string.h>

#include <gsInline.h>
#include <kernel.h>

#include "core/common.h"
#include "debug/perf.h"
#include "renderer/vu1_selftest_code.h"

#define REG32(a) (*(volatile uint32_t *)(a))
#define VIF1_STAT 0x10003C00u
#define VIF1_FBRST 0x10003C10u
#define VIF1_ERR 0x10003C20u
#define VIF1_CODE 0x10003C80u
#define VIF_ERR_ME0 0x2u
#define GIF_STAT_ADDR 0x10003020u
#define D1_CHCR 0x10009000u
#define D1_TADR 0x10009030u
#define D1_QWC 0x10009020u
#define D2_CHCR 0x1000A000u
#define D_ENABLER 0x1000F520u
#define D_ENABLEW 0x1000F590u
#define WAIT_CYCLES (EE_HZ / 10u)   /* 100 ms: a chain takes a few milliseconds */

static char g_fault[48];
static int (*g_idle)(void);

void vu1_set_idle_work(int (*fn)(void)) { g_idle = fn; }

const char *vu1_fault(void) { return g_fault[0] ? g_fault : NULL; }

/* VPU_STAT is a VU0 control register (COP2 number 29), not a memory address. */
static uint32_t vpu_stat(void)
{
    uint32_t v;
    __asm__ volatile("cfc2 %0, $29" : "=r"(v));
    return v;
}

void vu1_flush_cache(void) { FlushCache(0); }

int vu1_init(void)
{
    /* No libdma: its fast-wait setup changes the DMA priority control and stalls gsKit's own transfers. VIF1 needs only a reset. */
    REG32(VIF1_FBRST) = 0x1;   /* RST: reset VIF1 (also stops VU1) */
    REG32(VIF1_FBRST) = 0x0;
    /* On a console, chains sent with tag transfer can raise a "DMAtag mismatch" error that stalls VIF1 (a hardware fault;
     * an emulator does not show it), so it has to be told to ignore that error. The reset above clears the setting. */
    REG32(VIF1_ERR) = VIF_ERR_ME0;
    return 1;
}

/* Where the time spent waiting went. The three stages are sequential and partition the wait: DMA = the chain is still being read
 * by VIF1; VU1 = the DMA has finished but VIF1 / VU1 are not idle yet; GIF = VU1 is idle and only the GIF path is still moving
 * its packet to the GS (so the GS is draining it). Idle work done in the wait is not counted. */
static uint32_t g_diag[3], g_diag_waits;

void vu1_diag_take(uint32_t out[4])
{
    out[0] = g_diag[0]; out[1] = g_diag[1]; out[2] = g_diag[2]; out[3] = g_diag_waits;
    g_diag[0] = g_diag[1] = g_diag[2] = g_diag_waits = 0;
}

/* Waits for the VIF1 DMA channel, the VIF FIFO, VU1 and the GIF to go idle. Returns 0 on timeout. */
static int wait_idle(void)
{
    const uint32_t t0 = ee_cycles();
    uint32_t last = t0, other = 0;
    int stage = -1;   /* the stage the previous look found, so that the time since then is credited to it */
    g_diag_waits++;
    do {
        int dma_busy = (REG32(D1_CHCR) & 0x100u) != 0;                 /* STR */
        int fifo = ((REG32(VIF1_STAT) >> 24) & 0x1Fu) != 0;            /* FQC */
        int vu_busy = (vpu_stat() & 0x100u) != 0;                      /* VBS1 */
        int vif_busy = (REG32(VIF1_STAT) & 0x3u) != 0;                 /* VPS: not idle */
        int gif_busy = ((REG32(GIF_STAT_ADDR) >> 10) & 0x3u) != 0;          /* APATH */
        const uint32_t now = ee_cycles();
        if (stage >= 0) g_diag[stage] += now - last - other;
        last = now;
        other = 0;
        if (!dma_busy && !fifo && !vu_busy && !vif_busy && !gif_busy)
            return 1;
        stage = dma_busy ? 0 : (fifo || vu_busy || vif_busy) ? 1 : 2;
        if (g_idle) {   /* one small piece of other work, then look again */
            const uint32_t w0 = ee_cycles();
            if (g_idle()) { const uint32_t d = ee_cycles() - w0; perf_add(PERF_IN_WAIT, d); other = d; }
        }
    } while (ee_cycles() - t0 < WAIT_CYCLES);
    snprintf(g_fault, sizeof g_fault, "VU1 STOP V%08lX C%08lX P%lX D%03lX", (unsigned long)REG32(VIF1_STAT), (unsigned long)REG32(VIF1_CODE),
             (unsigned long)(vpu_stat() & 0xfffu), (unsigned long)(REG32(D1_CHCR) & 0xfffu));
    printf("vu1: %s (GIF %08lx)\n", g_fault, (unsigned long)REG32(GIF_STAT_ADDR));
    /* Give the path up: stop the DMA channel and reset VIF1. The world is drawn by the EE from now on. */
    DIntr();
    REG32(D_ENABLEW) = REG32(D_ENABLER) | 0x10000u;
    REG32(D1_CHCR) = 0;
    REG32(D_ENABLEW) = REG32(D_ENABLER) & ~0x10000u;
    EIntr();
    REG32(VIF1_FBRST) = 0x1;
    return 0;
}

static int g_busy;

int vu1_busy(void) { return g_busy; }

int vu1_wait(int perf_slot)
{
    if (!g_busy) return !g_fault[0];
    g_busy = 0;
    const uint32_t t0 = ee_cycles(), worked = perf_pending(PERF_IN_WAIT);
    const int ok = wait_idle();
    perf_add(perf_slot, ee_cycles() - t0 - (perf_pending(PERF_IN_WAIT) - worked));   /* only the time spent doing nothing */
    return ok;
}

int vu1_idle(void)
{
    if (!g_busy) return 1;
    if ((REG32(D1_CHCR) & 0x100u) || ((REG32(VIF1_STAT) >> 24) & 0x1Fu) || (vpu_stat() & 0x100u) || (REG32(VIF1_STAT) & 0x3u) ||
        ((REG32(GIF_STAT_ADDR) >> 10) & 0x3u))
        return 0;   /* the same five conditions as wait_idle */
    g_busy = 0;
    return 1;
}

void vu1_kick(const DmaTag *chain)
{
    vu1_wait(PERF_WAIT_VU);
    if (g_fault[0]) return;
    const uint32_t t0 = ee_cycles();
    while ((REG32(D2_CHCR) & 0x100u) && ee_cycles() - t0 < WAIT_CYCLES) {}   /* gsKit's GIF DMA must have drained first */
    const uint32_t t1 = ee_cycles();
    vu1_flush_cache();
    const uint32_t t2 = ee_cycles();
    perf_add(PERF_WAIT_DMA, t1 - t0);
    perf_add(PERF_FLUSH, t2 - t1);
    __asm__ volatile("sync.l" ::: "memory");
    REG32(D1_QWC) = 0;
    REG32(D1_TADR) = (uint32_t)chain & 0x0FFFFFFFu;
    __asm__ volatile("sync.l" ::: "memory");
    REG32(D1_CHCR) = 0x145;   /* from memory, source chain, TTE (tags carry VIFcodes), STR */
    __asm__ volatile("sync.l" ::: "memory");
    g_busy = 1;
#ifdef COD4PS2_VU_SERIAL
    vu1_wait(PERF_WAIT_VU);   /* measurement only: nothing overlaps the chain, so the wait stages add up to VIF1 + VU1 + GIF time */
#endif
}

unsigned vu1_mpg_tags(DmaTag *out, const uint32_t *code, unsigned n_instr)
{
    unsigned n = 0;
    for (unsigned at = 0; at < n_instr; at += 256u, n++) {
        const unsigned left = n_instr - at < 256u ? n_instr - at : 256u;   /* NUM 0 means 256 */
        out[n].tag = DMATAG((left + 1u) / 2u, DMA_ID_REF, code + 2u * at);
        out[n].vif[0] = VIF_NOP;
        out[n].vif[1] = VIF_MPG(left & 0xFFu, at);
    }
    return n;
}

int vu1_send(const DmaTag *chain, unsigned n_tags)
{
    (void)n_tags;
    vu1_kick(chain);
    return vu1_wait(PERF_WAIT_VU);
}

/* ------------------------------------------------------------------ stage 1 */

typedef struct __attribute__((aligned(16))) { uint32_t w[4]; } QW;

int vu1_selftest(GSGLOBAL *gs)
{
    static QW pkt[7];
    static DmaTag chain[3];

    /* GIF tag: NLOOP 3, EOP, PRE, PRIM = triangle | IIP, PACKED, NREG 2, REGS = RGBAQ, XYZ2. */
    const uint64_t prim = 3u | 8u;
    pkt[0].w[0] = 3u | 0x8000u;
    pkt[0].w[1] = (uint32_t)((1u << 14) | (prim << 15)) | (2u << 28);
    pkt[0].w[2] = 0x51u;
    pkt[0].w[3] = 0;
    const float vx[3] = { 200.0f, 330.0f, 265.0f }, vy[3] = { 330.0f, 330.0f, 200.0f };
    const uint32_t col[3][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 } };
    for (int i = 0; i < 3; i++) {
        QW *c = &pkt[1 + 2 * i], *p = &pkt[2 + 2 * i];
        c->w[0] = col[i][0]; c->w[1] = col[i][1]; c->w[2] = col[i][2]; c->w[3] = 0x80;
        p->w[0] = (uint32_t)gsKit_float_to_int_x(gs, vx[i]);
        p->w[1] = (uint32_t)gsKit_float_to_int_y(gs, vy[i]);
        p->w[2] = 60000u;
        p->w[3] = 0;
    }

    const unsigned n_instr = (unsigned)sizeof vu1_selftest_code / 8u;
    const unsigned prog_qw = (n_instr + 1u) / 2u;
    chain[0].tag = DMATAG(prog_qw, DMA_ID_REF, vu1_selftest_code);
    chain[0].vif[0] = VIF_NOP;
    chain[0].vif[1] = VIF_MPG(n_instr, 0);
    chain[1].tag = DMATAG(7, DMA_ID_REF, pkt);
    chain[1].vif[0] = VIF_STCYCL(1, 1);
    chain[1].vif[1] = VIF_UNPACK(VIF_FMT_V4_32, 7, 0, 0, 0);
    chain[2].tag = DMATAG(0, DMA_ID_END, 0);
    chain[2].vif[0] = VIF_MSCAL(0);
    chain[2].vif[1] = VIF_FLUSHE;
    return vu1_send(chain, 3);
}
