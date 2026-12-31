#ifndef PUDDLE_REQSIG_H
#define PUDDLE_REQSIG_H

/* Request signatures: how Alice's Puddle proves to Bob's that a request is from Alice, on every
 * request. Rules in docs/streams.md ("Request signatures"); the bytes are libpuddle-proto's (third_party/protocol/lib), and
 * this is Puddle's face on them: signing with its identity. The header is
 *
 *   X-Puddle-Signature: v1 id=<sender id>; kid=<key id>; ts=<ms>; nonce=<base64>; sig=<base64>
 *
 * with `sig` an Ed25519 signature over: "puddle-request-v1", METHOD, request target, hex SHA-256 of the
 * body, ts, nonce and the recipient's user id, one per line. */

#include "core/identity.h"
#include "http/verify.h"

#include <puddle_proto.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The recipient to sign for when the sender does not know who lives at an address yet (a first request, see streams.md). Only a
 * route that says it takes such requests accepts one; everywhere else it is the usual 404. */
#define PUDDLE_RECIPIENT_ANY "*"

/* Alice's side: build the header value for a request to `recipient_id`. `now_ms` 0 = now.
 * 0 or -1 (bad input, or `cap` too small; 400 bytes is plenty). */
int puddle_reqsig_sign(puddle_identity *me, const char *method, const char *target, const void *body,
                       size_t body_len, const char *recipient_id, int64_t now_ms, char *out, size_t cap);

/* This Puddle's identity as a signer for libpuddle-proto's calls (and http/send.h); `id` is filled and must outlive it. */
void puddle_identity_signer(puddle_identity *me, char id[PUDDLE_USER_ID_LEN + 1], pp_signer *out);

/* The same, for a signer that is not this Puddle's identity: a paired phone, with its device id as `signer_id`
 * (docs/identity.md, "Devices"). */
int puddle_reqsig_sign_as(const char *signer_id, const unsigned char sign_pub[32], puddle_sign_fn sign, void *user, const char *method,
                          const char *target, const void *body, size_t body_len, const char *recipient_id, int64_t now_ms, char *out,
                          size_t cap);

/* ---- sealed requests (the protocol's spec/09: bodies sealed to keys, so TLS is transport only) ----
 *
 *   X-Puddle-Seal: v1 kid=<hex SHA-256 of the recipient's sealing key>; enc=<base64 of HPKE's enc>
 *
 * The body is sealed (base/seal.h) to the recipient's key with info "puddle-seal-v1\n<sender>\n<recipient>\n<nonce>" and aad
 * "<METHOD>\n<target>", and the signature covers the sealed bytes. The answer comes back in records under `answer_key`. */

int puddle_seal_request(puddle_identity *me, const char *method, const char *target, const void *body, size_t body_len,
                        const char *recipient_id, const unsigned char seal_pub[32], int64_t now_ms, puddle_sealed_request *out);
int puddle_seal_request_as(const char *signer_id, const unsigned char sign_pub[32], puddle_sign_fn sign, void *user, const char *method,
                           const char *target, const void *body, size_t body_len, const char *recipient_id,
                           const unsigned char seal_pub[32], int64_t now_ms, puddle_sealed_request *out);
/* ---- receipts: Bob's side signing for an answer, Alice's side checking it (spec/02 and spec/09 of the protocol) ----
 *
 *   X-Puddle-Receipt: v2 id=<responder id>; kid=<key id>; sig=<base64>
 *
 * `sig` is an Ed25519 signature over "puddle-receipt-v2", the responder's id, the request's nonce, the status and the hex
 * SHA-256 of the answer's body exactly as sent (sealed, when it is), one per line. No certificate: TLS is transport only. */


/* Sign for the answer to the request with `nonce`. 0 or -1. */
int puddle_receipt_sign(puddle_identity *me, const char *nonce, int status, const void *body, size_t body_len, char *out, size_t cap);
/* The same, for a body that is not in memory (a file sent from disk): `body_hash_hex` is the SHA-256 of exactly the bytes sent. */
int puddle_receipt_sign_hash(puddle_identity *me, const char *nonce, int status, const char *body_hash_hex, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
