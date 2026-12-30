#ifndef PUDDLE_LOCKED_H
#define PUDDLE_LOCKED_H

/* A locked Puddle (ezp2p/puddle#141, the wiki's protocol/unlock): its data is encrypted and nothing here opens it, so it waits
 * for someone who can. It answers one path, and everything else 404:
 *
 *   GET  /unlock/v1?id=<its user id>   what to seal to: a key made at this start, held only in memory, signed by the unlock key
 *   POST /unlock/v1?id=<its user id>   {"kind","enc","sealed"}: a wrapping key sealed to it. 204 unlocked, else 404
 *
 * Asked with another id, or none, it is the 404 too: a stranger learns nothing. */

#include "core/config.h"
#include "core/identity.h"

#include <puddle_proto.h>

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Serve until unlocked: 0 and the history key (remembered for the process too, as service/unlock.h). 1 when `stopped` says so.
 * -1 with `err` if it can't: no unlock key yet (not started since this was added), or it can't listen. */
int puddle_locked_serve(const puddle_config *cfg, int (*stopped)(void), unsigned char hk[32], char *err, size_t errlen);

/* An offer, read from GET's answer and checked: that it is the Puddle `id`'s, by its chain, which certifies the unlock key,
 * which signs for the fresh key. 0, or -1. */
typedef struct {
    char kid[PP_HISTORY_KID_LEN + 1];
    unsigned char key[32];
    puddle_chain_head head;
} puddle_unlock_offer;
int puddle_unlock_offer_read(const char *json, size_t len, const char *id, puddle_unlock_offer *out);
/* POST's body for it: `kw` sealed as `kind`. Its length, or 0. */
size_t puddle_unlock_body(const puddle_unlock_offer *o, const char *kind, const unsigned char kw[32], char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
