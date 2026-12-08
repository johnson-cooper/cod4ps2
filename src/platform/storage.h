/* CoD4PS2 - booting from a USB stick or an MMCE memory card device on a console. Whoever started the program may have
 * left any set of IOP modules behind, so for those devices the IOP is reset and the drivers built into the ELF are
 * loaded. Started from anywhere else (host: in an emulator) nothing is touched. SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_STORAGE_H
#define COD4PS2_STORAGE_H

/* Call after fs_init and before pad, network or audio. Returns NULL when the data can be read (or there was nothing to
 * do), else a message for the screen. */
const char *storage_init(const char *argv0);
/* 1 when storage_init loaded SIO2MAN and PADMAN: the pad code must not load the BIOS ones as well. */
int storage_has_pad_modules(void);

#endif
