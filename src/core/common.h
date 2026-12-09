/* CoD4PS2 - common types and the EE cycle counter.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_COMMON_H
#define COD4PS2_COMMON_H

#include <stddef.h>
#include <stdint.h>

#define COD4PS2_VERSION "0.0.6-dev"
#define EE_HZ 294912000u
#define KIB(n) ((size_t)(n) * 1024u)
#define MIB(n) ((size_t)(n) * 1024u * 1024u)

/* The EE's COP0 Count register ticks once per CPU cycle (294.912 MHz) and wraps every ~14.5 s;
 * differences of two reads are exact as long as they are less than one wrap apart. */
static inline uint32_t ee_cycles(void)
{
    uint32_t c;
    __asm__ volatile("mfc0 %0, $9" : "=r"(c));
    return c;
}

#endif
