/* SPDX-License-Identifier: GPL-3.0-only */
#include "debug/perf.h"
#include "platform/gfx.h"
#include "renderer/vu1.h"

#include <dmaKit.h>
#include <stdio.h>

#include "core/common.h"

GSGLOBAL *gfx_init(void)
{
    /* Persistent queue is unused for now; one-shot queue holds one frame of primitives. */
    GSGLOBAL *gs = gsKit_init_global_custom(MIB(1) + KIB(512), KIB(16));

    gs->Mode = gsKit_check_rom();   /* console's native video format */
    gs->Interlace = GS_INTERLACED;
    gs->Field = GS_FIELD;
    gs->Width = SCREEN_W;
    gs->Height = SCREEN_H;
    /* 16-bit dithered colour + 16-bit Z: leaves ~2.6 MiB of the 4 MiB VRAM for textures. */
    gs->PSM = GS_PSM_CT16;
    gs->PSMZ = GS_PSMZ_16S;
    gs->Dithering = GS_SETTING_ON;
    gs->ZBuffering = GS_SETTING_ON;
    gs->DoubleBuffering = GS_SETTING_ON;
    gs->PrimAAEnable = GS_SETTING_OFF;

    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8,
                1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    gsKit_init_screen(gs);
    gsKit_mode_switch(gs, GS_ONESHOT);

    gs->Test->ZTST = 2;   /* GEQUAL: a larger Z value is nearer */
    gsKit_set_test(gs, GS_ZTEST_ON);

    /* gsKit_init_screen replaces Z16S with Z16 behind a CT16 frame: report what is really in use */
    printf("gfx: %s %dx%d interlaced field, CT16 + %s, VRAM after buffers %u KiB\n",
           gs->Mode == GS_MODE_PAL ? "PAL" : "NTSC", gs->Width, gs->Height,
           gs->PSMZ == GS_PSMZ_16S ? "Z16S" : "Z16", (unsigned)(gs->CurrentPointer / 1024));
    return gs;
}

static int g_narrow_clear = 1;

void gfx_set_narrow_clear(int on) { g_narrow_clear = on; }

/* The screen clear in 32-pixel columns, which suits the GS's page layout with a depth buffer; gsKit_clear's are 64 wide. */
void gfx_begin_frame(GSGLOBAL *gs, uint64_t clear_rgba)
{
    if (!g_narrow_clear) {
        gsKit_clear(gs, clear_rgba);
        return;
    }
    const uint8_t ztst = gs->Test->ZTST;
    gsKit_set_test(gs, GS_ZTEST_OFF);
    for (int x = 0; x < gs->Width; x += 32)
        gsKit_prim_sprite(gs, (float)x, 0.0f, (float)(x + 32 < gs->Width ? x + 32 : gs->Width), (float)gs->Height, 0, clear_rgba);
    gs->Test->ZTST = ztst;
    gsKit_set_test(gs, 0);
}

uint32_t gfx_end_frame(GSGLOBAL *gs, int hold_30hz)
{
    /* 30 Hz means flipping no sooner than the second vertical sync after the last flip. gsKit_sync_flip itself waits for
     * the next sync, so an extra wait is only needed when the frame was finished before the first one went by. (Waiting
     * unconditionally put every frame that took more than one field on the third sync: 20 fps instead of 30.) */
    static uint32_t flipped_at;
    const uint32_t field = gs->Mode == GS_MODE_PAL ? 5898240u : 4920115u;   /* EE cycles per field: 50 / 59.94 Hz */
    vu1_wait(PERF_WAIT_END);
    const uint32_t t0 = ee_cycles();
    gsKit_queue_exec(gs);
    const uint32_t t1 = ee_cycles();
    perf_add(PERF_GS_SEND, t1 - t0);
    if (hold_30hz && ee_cycles() - flipped_at < field - field / 32u) {
        gsKit_vsync_wait();
#ifdef COD4PS2_DEV
        perf_add(PERF_EXTRA_SYNC, 1);
#endif
    }
    gsKit_sync_flip(gs);
    flipped_at = ee_cycles();
    perf_add(PERF_VSYNC, flipped_at - t1);
    return flipped_at;
}

unsigned gfx_vram_used(const GSGLOBAL *gs) { return gs->CurrentPointer; }
