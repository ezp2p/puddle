#include "http/verify.h"

#include "platform/clock.h"

/* Puddle's clock (platform/clock.h); the library's own is the wall clock too, but this is the one Puddle's tests know. */
static int64_t at_or_now(int64_t at_ms)
{
    return at_ms ? at_ms : puddle_wall_ms();
}

int puddle_reqsig_parse(const char *header, puddle_reqsig *out)
{
    return pp_reqsig_parse(header, out);
}

puddle_replay *puddle_replay_new(size_t capacity)
{
    return pp_replay_new(capacity);
}

void puddle_replay_free(puddle_replay *r)
{
    pp_replay_free(r);
}

puddle_authn puddle_reqsig_authenticate(const char *header, const char *method, const char *target, const void *body, size_t body_len,
                                        const char *my_id, puddle_peer_key_fn lookup, void *user, puddle_replay *replay, int64_t at_ms,
                                        puddle_reqsig *out)
{
    return pp_reqsig_authenticate(header, method, target, body, body_len, my_id, lookup, user, replay, at_or_now(at_ms), out);
}

static puddle_receipt_check from_pp(pp_receipt_check c)
{
    switch (c) {
    case PP_RECEIPT_OK: return PUDDLE_RECEIPT_OK;
    case PP_RECEIPT_MISSING: return PUDDLE_RECEIPT_MISSING;
    case PP_RECEIPT_WRONG_KEY: return PUDDLE_RECEIPT_WRONG_KEY;
    default: return PUDDLE_RECEIPT_BAD;
    }
}

puddle_receipt_check puddle_receipt_verify(const char *header, const char *peer_id, const unsigned char peer_pub[32], const char *nonce,
                                           int status, const void *body, size_t body_len)
{
    char hash[65];
    pp_sha256_hex(body ? body : "", body ? body_len : 0, hash);
    return puddle_receipt_verify_hash(header, peer_id, peer_pub, nonce, status, hash);
}

puddle_receipt_check puddle_receipt_verify_hash(const char *header, const char *peer_id, const unsigned char peer_pub[32], const char *nonce,
                                                int status, const char *body_hash_hex)
{
    return from_pp(pp_receipt_verify(header, peer_id, peer_pub, nonce, status, body_hash_hex));
}

size_t puddle_seal_info(const char *sender_id, const char *recipient_id, const char *nonce, char *out, size_t cap)
{
    return pp_seal_info(sender_id, recipient_id, nonce, out, cap);
}

size_t puddle_seal_aad(const char *method, const char *target, char *out, size_t cap)
{
    return pp_seal_aad(method, target, out, cap);
}

void puddle_sealed_request_free(puddle_sealed_request *r)
{
    pp_sealed_request_free(r);
}

int puddle_seal_header_parse(const char *header, char kid[65], unsigned char enc[PUDDLE_SEAL_ENC_LEN])
{
    return pp_seal_header_parse(header, kid, enc);
}
