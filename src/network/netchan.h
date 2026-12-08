/* Sequenced datagram channel of the cod4-decomp native protocol (crates/net/src/netchan.rs): u32 LE sequence (top bit = fragment),
 * fragments add u16 start + u16 length; a fragment shorter than NC_FRAGMENT_SIZE ends its message. Portable C99, no allocation:
 * the caller gives the reassembly buffer. SPDX-License-Identifier: GPL-3.0-only */
#ifndef NETCHAN_H
#define NETCHAN_H
#include <stddef.h>
#include <stdint.h>

#define NC_FRAGMENT_SIZE 1200u
#define NC_MAX_MESSAGE (64u * 1024u)
#define NC_OVERHEAD 4u
#define NC_MAX_DATAGRAM (8u + NC_FRAGMENT_SIZE)

typedef struct Netchan {
    uint32_t out_seq, in_seq, dropped;
    uint32_t frag_seq;
    uint64_t frag_mask;
    uint32_t frag_end;       /* message length once its short last fragment arrived; valid if frag_have_end */
    int frag_have_end;
    uint8_t *frag_buf;       /* caller-owned, frag_cap bytes (NC_MAX_MESSAGE for full compatibility) */
    uint32_t frag_cap;
    uint64_t bytes_out, packets_out, bytes_in, packets_in;
} Netchan;

typedef void (*NetchanSend)(void *ctx, const uint8_t *data, size_t len);

void netchan_init(Netchan *c, uint8_t *frag_buf, uint32_t frag_cap);
/* Sends `msg` as one datagram or as fragments through `send`. Returns 0 if msg_len exceeds NC_MAX_MESSAGE. */
int netchan_transmit(Netchan *c, const uint8_t *msg, uint32_t msg_len, NetchanSend send, void *ctx);
/* Takes one received datagram. Returns 1 and fills out/out_len when a whole message newer than anything accepted completed. */
int netchan_process(Netchan *c, const uint8_t *pkt, size_t pkt_len, uint8_t *out, uint32_t out_cap, uint32_t *out_len);

#endif
