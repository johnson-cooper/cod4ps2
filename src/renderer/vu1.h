/* CoD4PS2 - VU1 / VIF1 plumbing: microprogram upload, DMA chains, completion waits.
 * Only built for the EE. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_VU1_H
#define COD4PS2_VU1_H

#include <stdint.h>

#include <gsKit.h>

/* VIFcode encodings (EE User's Manual, VIF chapter). */
#define VIF_NOP 0x00000000u
#define VIF_STCYCL(cl, wl) ((0x01u << 24) | ((uint32_t)(wl) << 8) | (uint32_t)(cl))
#define VIF_BASE(v) ((0x03u << 24) | (uint32_t)(v))
#define VIF_OFFSET(v) ((0x02u << 24) | (uint32_t)(v))
#define VIF_ITOP(n) ((0x04u << 24) | (uint32_t)(n))
#define VIF_FLUSHE (0x10u << 24)
#define VIF_FLUSH (0x11u << 24)
#define VIF_MSCAL(addr) ((0x14u << 24) | (uint32_t)(addr))
#define VIF_MSCNT (0x17u << 24)
#define VIF_DIRECT(qwc) ((0x50u << 24) | (uint32_t)(qwc))
#define VIF_MPG(num, addr) ((0x4Au << 24) | ((uint32_t)(num) << 16) | (uint32_t)(addr))
/* UNPACK formats: vn << 2 | vl. */
#define VIF_FMT_V4_32 12u
#define VIF_FMT_V4_16 13u
#define VIF_FMT_V2_16 5u
#define VIF_FMT_V4_8 14u
/* num vectors, flg = add TOPS to the address, usn = zero-extend (unsigned) instead of sign-extend. */
#define VIF_UNPACK(fmt, num, addr, flg, usn) \
    ((((0x60u | (uint32_t)(fmt)) << 24)) | ((uint32_t)(num) << 16) | ((uint32_t)(flg) << 15) | ((uint32_t)(usn) << 14) | (uint32_t)(addr))

/* One 128-bit DMA chain entry: the DMA tag plus up to two VIFcodes that are sent ahead of the tag's data (needs TTE). */
typedef struct __attribute__((aligned(16))) {
    uint64_t tag;
    uint32_t vif[2];
} DmaTag;

#define DMA_ID_REF 3u
#define DMA_ID_CNT 1u
#define DMA_ID_END 7u
#define DMATAG(qwc, id, addr) ((uint64_t)(qwc) | ((uint64_t)(id) << 28) | ((uint64_t)((uint32_t)(addr) & 0x0FFFFFFFu) << 32))

/* Chain entries that load a microprogram at micro memory address 0: one MPG per 256 instruction pairs. Needs an even n_instr and
 * 16-byte aligned code; writes (n_instr + 255) / 256 entries to out and returns that number. */
unsigned vu1_mpg_tags(DmaTag *out, const uint32_t *code, unsigned n_instr);
int vu1_init(void);                          /* resets VIF1 and the DMA channel; returns 1 on success */
void vu1_flush_cache(void);                  /* writes back the data cache before DMA reads main memory */
int vu1_send(const DmaTag *chain, unsigned n_tags);   /* sends a chain on VIF1 (tag transfer on) and waits until VU1 and the GIF are idle */
/* The same without the final wait. Until vu1_wait returns, the chain and what it refers to must not change, and nothing may go
 * to the GS by another path (gsKit_queue_exec, a texture upload, the screen flip). */
void vu1_kick(const DmaTag *chain);
int vu1_wait(int perf_slot);   /* for the chain in flight, if any; the idle time is counted under perf_slot. 0 = it timed out */
int vu1_busy(void);            /* a chain was kicked and has not been waited for */
int vu1_idle(void);            /* without waiting: 1 when no chain is in flight or the last one has finished */
/* While vu1_send waits it calls `fn` again and again; each call does one short piece of work and returns 1, or 0 when there is
 * none. The work must not touch anything the chain reads. NULL turns it off. */
void vu1_set_idle_work(int (*fn)(void));
/* NULL while VU1 works. After a chain did not finish in time: the registers at that moment; vu1_send then does nothing. */
const char *vu1_fault(void);
/* Stage 1: uploads the self-test microprogram and has VU1 kick one hand-built triangle to the GS. Returns 1 on success. */
int vu1_selftest(GSGLOBAL *gs);
/* Wait time since the last call, in EE cycles, by stage (they partition it, they do not overlap): out[0] VIF1 DMA still reading the
 * chain, out[1] DMA done but VIF1/VU1 busy, out[2] only the GIF path busy (GS draining), out[3] number of waits that had to poll. */
void vu1_diag_take(uint32_t out[4]);

#endif
