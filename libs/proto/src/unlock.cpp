/* Unlocking from a device (the wiki's protocol/unlock). See puddle_proto.h. */
#include "puddle_proto.h"

#include <openssl/crypto.h>

#include <string.h>

#include <string>

namespace {

std::string hex32(const unsigned char b[32])
{
    char out[65];
    pp_hex_encode(b, 32, out);
    return out;
}

bool kid_ok(const char *kid)
{
    return kid && strlen(kid) == PP_HISTORY_KID_LEN;
}

std::string cert_text(const char *id, const unsigned char pub[32])
{
    return std::string("puddle-unlock-cert-v1\n") + id + "\n" + hex32(pub) + "\n";
}

std::string offer_text(const char *id, const char *kid, const unsigned char epk[32])
{
    return std::string("puddle-unlock-offer-v1\n") + id + "\n" + kid + "\n" + hex32(epk) + "\n";
}

int verify(const unsigned char pub[32], const std::string &text, const char *b64)
{
    unsigned char sig[66];
    size_t n = 0;
    return b64 && strlen(b64) == PP_UNLOCK_SIG_LEN && pp_base64_decode(b64, sig, sizeof sig, &n) == 0 && n == 64 &&
                   pp_ed25519_verify(pub, text.data(), text.size(), sig) == 1
               ? 1
               : 0;
}

std::string seal_info(const char *kid, const unsigned char epk[32])
{
    return std::string("puddle-unlock-v1\n") + kid + "\n" + hex32(epk);
}

} // namespace

int pp_unlock_cert_sign(const pp_signer *identity, const unsigned char unlock_pub[32], char out[PP_UNLOCK_SIG_LEN + 1])
{
    unsigned char sig[64];
    if (!identity || !pp_id_valid(identity->id))
        return -1;
    std::string t = cert_text(identity->id, unlock_pub);
    if (identity->sign(identity->user, t.data(), t.size(), sig) != 0)
        return -1;
    return pp_base64_encode(sig, 64, out, PP_UNLOCK_SIG_LEN + 1) == PP_UNLOCK_SIG_LEN ? 0 : -1;
}

int pp_unlock_cert_verify(const char *id, const unsigned char identity_pub[32], const unsigned char unlock_pub[32], const char *sig)
{
    return id && pp_id_valid(id) ? verify(identity_pub, cert_text(id, unlock_pub), sig) : 0;
}

int pp_unlock_offer_sign(const unsigned char unlock_seed[32], const char *id, const char *kid, const unsigned char epk[32],
                         char out[PP_UNLOCK_SIG_LEN + 1])
{
    unsigned char sig[64];
    if (!id || !pp_id_valid(id) || !kid_ok(kid))
        return -1;
    std::string t = offer_text(id, kid, epk);
    if (pp_ed25519_sign(unlock_seed, t.data(), t.size(), sig) != 0)
        return -1;
    return pp_base64_encode(sig, 64, out, PP_UNLOCK_SIG_LEN + 1) == PP_UNLOCK_SIG_LEN ? 0 : -1;
}

int pp_unlock_offer_verify(const unsigned char unlock_pub[32], const char *id, const char *kid, const unsigned char epk[32], const char *sig)
{
    return id && pp_id_valid(id) && kid_ok(kid) ? verify(unlock_pub, offer_text(id, kid, epk), sig) : 0;
}

int pp_unlock_seal(const unsigned char epk[32], const char *kid, const char *kind, const unsigned char kw[32], const unsigned char *sk_e,
                   unsigned char enc[PP_SEAL_ENC_LEN], unsigned char ct[32 + PP_SEAL_TAG_LEN])
{
    if (!kid_ok(kid) || !kind || !*kind)
        return -1;
    std::string info = seal_info(kid, epk);
    pp_hpke ctx;
    int rc = sk_e ? pp_hpke_sender_with(sk_e, epk, info.data(), info.size(), enc, &ctx)
                  : pp_hpke_sender(epk, info.data(), info.size(), enc, &ctx);
    if (rc == 0)
        rc = pp_hpke_seal(&ctx, kind, strlen(kind), kw, 32, ct);
    OPENSSL_cleanse(&ctx, sizeof ctx);
    return rc == 0 ? 0 : -1;
}

int pp_unlock_open(const unsigned char esk[32], const char *kid, const char *kind, const unsigned char enc[PP_SEAL_ENC_LEN],
                   const unsigned char ct[32 + PP_SEAL_TAG_LEN], unsigned char kw[32])
{
    unsigned char epk[32];
    if (!kid_ok(kid) || !kind || !*kind || pp_x25519_public(esk, epk) != 0)
        return -1;
    std::string info = seal_info(kid, epk);
    pp_hpke ctx;
    int rc = pp_hpke_receiver(enc, esk, info.data(), info.size(), &ctx);
    if (rc == 0)
        rc = pp_hpke_open(&ctx, kind, strlen(kind), ct, 32 + PP_SEAL_TAG_LEN, kw);
    OPENSSL_cleanse(&ctx, sizeof ctx);
    return rc == 0 ? 0 : -1;
}
