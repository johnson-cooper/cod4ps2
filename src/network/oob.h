/* Client-side out-of-band packets of the cod4-decomp native protocol (crates/net/src/oob.rs, PROTOCOL 28): 0xffffffff then one
 * line of text. Subset: what a client sends (getchallenge, connect, getinfo, disconnect) and what it must understand
 * (challengeResponse, connectResponse, infoResponse, error). Portable C99, no allocation. SPDX-License-Identifier: GPL-3.0-only */
#ifndef OOB_H
#define OOB_H
#include <stddef.h>
#include <stdint.h>

#define OOB_PROTOCOL 28u
#define OOB_MAX_KV 24
#define OOB_STR 64

typedef enum { OOB_NONE = 0, OOB_CHALLENGE, OOB_CONNECT_RESPONSE, OOB_INFO_RESPONSE, OOB_ERROR, OOB_OTHER } OobKind;

typedef struct {
    OobKind kind;
    uint32_t challenge;                       /* OOB_CHALLENGE */
    int xproto;                               /* OOB_CHALLENGE: a CoD4x server answered (the challenge is its signed number) */
    char text[256];                           /* OOB_ERROR */
    int n_kv;                                 /* OOB_INFO_RESPONSE */
    char key[OOB_MAX_KV][OOB_STR], val[OOB_MAX_KV][OOB_STR];
} OobMsg;

int oob_is(const uint8_t *pkt, size_t len);
/* Each encoder writes the whole datagram (marker included) and returns its length, or 0 if `cap` is too small. */
size_t oob_encode_getchallenge(uint8_t *out, size_t cap);
size_t oob_encode_connect(uint8_t *out, size_t cap, uint32_t challenge, uint32_t protocol, uint16_t qport, uint32_t pure, const char *name, const char *password);
size_t oob_encode_getinfo(uint8_t *out, size_t cap, uint32_t challenge);
size_t oob_encode_disconnect(uint8_t *out, size_t cap);
/* Returns 1 and fills `m` for an OOB packet (kind OOB_OTHER for ones a client ignores), 0 if not OOB or malformed. */
int oob_parse(const uint8_t *pkt, size_t len, OobMsg *m);
const char *oob_info_get(const OobMsg *m, const char *key);   /* NULL if absent */

#endif
