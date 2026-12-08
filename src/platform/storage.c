/* SPDX-License-Identifier: GPL-3.0-only */
#include "platform/storage.h"

#include <debug.h>
#include <delaythread.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <kernel.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <sifrpc.h>
#include <stdio.h>
#include <string.h>

#define NEWLIB_PORT_AWARE   /* only fileXioInit is called; it routes fopen through fileXio */
#include <fileXio_rpc.h>

#include "filesystem/fs.h"

#include "bdm_irx.h"
#include "bdmfs_fatfs_irx.h"
#include "filexio_irx.h"
#include "iomanx_irx.h"
#include "mmceman_irx.h"
#include "padman_irx.h"
#include "sio2man_irx.h"
#include "usbd_irx.h"
#include "usbmass_bd_irx.h"

#define WAIT_TRIES 100   /* of 100 ms: a USB stick takes a few seconds to appear */

static int g_pad_modules;

int storage_has_pad_modules(void) { return g_pad_modules; }

static int load(const char *name, void *irx, unsigned size)
{
    int ret = 0;
    const int id = SifExecModuleBuffer(irx, size, 0, NULL, &ret);
    const int ok = id >= 0 && ret != 1;   /* ret 1: the module did not stay */
    scr_printf("  %s %s (%d, %d)\n", name, ok ? "ok" : "FAILED", id, ret);
    printf("storage: %s id %d ret %d\n", name, id, ret);
    return ok;
}

#define LOAD(name) load(#name, name##_irx, size_##name##_irx)

static int opens(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

const char *storage_init(const char *argv0)
{
    const int usb = argv0 && strncmp(argv0, "mass", 4) == 0;
    const int mmce = argv0 && strncmp(argv0, "mmce", 4) == 0;
    if (!usb && !mmce) return NULL;

    init_scr();
    scr_printf("\n\n  COD4PS2: starting from %s\n  %s\n\n", usb ? "USB" : "MMCE", argv0);

    SifInitRpc(0);
    while (!SifIopReset("", 0)) {}
    while (!SifIopSync()) {}
    SifInitRpc(0);
    SifLoadFileInit();
    SifInitIopHeap();
    if (sbv_patch_enable_lmb() != 0 || sbv_patch_disable_prefix_check() != 0) return "COULD NOT PREPARE THE IOP";

    if (!LOAD(iomanx) || !LOAD(filexio)) return "A FILE MODULE DID NOT LOAD";
    if (fileXioInit() < 0) return "FILEXIO DID NOT ANSWER";
    if (!LOAD(sio2man)) return "SIO2MAN DID NOT LOAD";
    if (mmce && !LOAD(mmceman)) return "MMCEMAN DID NOT LOAD";
    if (!LOAD(padman)) return "PADMAN DID NOT LOAD";
    g_pad_modules = 1;
    if (usb && (!LOAD(usbd) || !LOAD(bdm) || !LOAD(bdmfs_fatfs) || !LOAD(usbmass_bd))) return "A USB MODULE DID NOT LOAD";

    scr_printf("\n  waiting for the data folder...\n");
    char data[160];
    snprintf(data, sizeof data, "%scod4ps2/weapons.tbl", fs_root());
    for (int i = 0; i < WAIT_TRIES; i++) {
        if (opens(data)) {
            printf("storage: data found after %d tries\n", i);
            return NULL;
        }
        DelayThread(100000);
    }
    return opens(argv0) ? "NO cod4ps2 FOLDER (WITH weapons.tbl) NEXT TO THE PROGRAM" : "THE DEVICE DID NOT ANSWER";
}
