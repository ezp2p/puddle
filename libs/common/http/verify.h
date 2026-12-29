#ifndef PUDDLE_VERIFY_H
#define PUDDLE_VERIFY_H

/* The half of request signatures that needs no identity of one's own: checking who a request or an answer is from, and the
 * types of a sealed request. The bytes are libpuddle-proto's (../lib); the header is
 *
 *   X-Puddle-Signature: v1 id=<sender id>; kid=<key id>; ts=<ms>; nonce=<base64>; sig=<base64>
 *
 * A program signs with a signer of its own (pp_signer). */

#include "base/delivery.h"
#include "base/seal.h"

#include <puddle_proto.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_SIG_WINDOW_MS PP_SIG_WINDOW_MS

#define PUDDLE_RECEIPT_MAX PP_RECEIPT_MAX /* room for the header value */

typedef pp_reqsig puddle_reqsig;

/* Something that signs: `user` is whatever holds the key. 0 or -1. */
typedef int (*puddle_sign_fn)(void *user, const void *data, size_t len, unsigned char sig[64]);

typedef pp_sealed_request puddle_sealed_request; /* signature, seal, nonce, body (malloc'd), body_len, answer_key */

void puddle_sealed_request_free(puddle_sealed_request *r);

/* The HPKE info and aad both sides compute. The length, or 0 if it doesn't fit. */
size_t puddle_seal_info(const char *sender_id, const char *recipient_id, const char *nonce, char *out, size_t cap);
size_t puddle_seal_aad(const char *method, const char *target, char *out, size_t cap);

/* The recipient's side: parse X-Puddle-Seal. 0 or -1. */
int puddle_seal_header_parse(const char *header, char kid[65], unsigned char enc[PUDDLE_SEAL_ENC_LEN]);

#define PUDDLE_SEALED_TYPE PP_SEALED_TYPE

/* Strictly parse a header value: exact field order, exact formats, nothing extra. 0 or -1. */
int puddle_reqsig_parse(const char *header, puddle_reqsig *out);

/* Remembers nonces for ten minutes so a captured request can't be replayed. */
typedef struct pp_replay puddle_replay;
puddle_replay *puddle_replay_new(size_t capacity); /* a power of two >= 8; 0 = 65536 */
void puddle_replay_free(puddle_replay *r);

typedef pp_authn puddle_authn;
#define PUDDLE_AUTHN_OK PP_AUTHN_OK             /* authenticated */
#define PUDDLE_AUTHN_REJECT PP_AUTHN_REJECT     /* not authenticated: answer as if the path did not exist */
#define PUDDLE_AUTHN_SKEW PP_AUTHN_SKEW         /* authenticated, but ts is off by more than five minutes */
#define PUDDLE_AUTHN_REPLAYED PP_AUTHN_REPLAYED /* authenticated, but this exact request was already seen */
#define PUDDLE_AUTHN_BUSY PP_AUTHN_BUSY         /* authenticated, but the nonce memory is full */

/* Look up the sender's *current* signing key. `kid` is the key id the request names. Return 1 and fill
 * `sign_pub` only if `sender_id` is someone we know and `kid` is their current key; a retired key must
 * return 0. For a stream request from a stranger, return the key from the chain in the body. */
typedef int (*puddle_peer_key_fn)(void *user, const char *sender_id, const char *kid, unsigned char sign_pub[32]);

/* Bob's side: decide whether a request really is from who it says. In this order, stopping at the
 * first failure: parse; sender and key known; signature (which covers `my_id`, so a request meant for
 * another Puddle fails here); clock; replay. Everything up to the signature is REJECT, so a stranger
 * learns nothing. The nonce is remembered only after the signature has passed. `out` may be NULL. */
puddle_authn puddle_reqsig_authenticate(const char *header, const char *method, const char *target,
                                        const void *body, size_t body_len, const char *my_id,
                                        puddle_peer_key_fn lookup, void *user, puddle_replay *replay,
                                        int64_t now_ms, puddle_reqsig *out);

/* puddle_receipt_check is in base/delivery.h, beside the reply it describes */

/* Alice's side: is `header` (NULL or "" = none) the receipt `peer_id`, whose current key is `peer_pub`, gives for the
 * request with `nonce`, answered `status` with `body`? */
puddle_receipt_check puddle_receipt_verify(const char *header, const char *peer_id, const unsigned char peer_pub[32], const char *nonce,
                                           int status, const void *body, size_t body_len);
/* The same, for a body that was not kept in memory (a download written to a file): `body_hash_hex` is its SHA-256. */
puddle_receipt_check puddle_receipt_verify_hash(const char *header, const char *peer_id, const unsigned char peer_pub[32], const char *nonce,
                                                int status, const char *body_hash_hex);

#ifdef __cplusplus
}
#endif
#endif
