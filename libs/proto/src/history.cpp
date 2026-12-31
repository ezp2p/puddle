/* Keeping history at rest (the wiki's protocol/storage): the history key, what it is wrapped in, tags, and encrypted
 * blobs. See puddle_proto.h, "keeping history". */
#include "puddle_proto.h"

#include <cstdio>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

#include <string.h>

#include <string>

namespace {

const char kKidInfo[] = "puddle-history-kid-v1";
const char kTagInfo[] = "puddle-history-tag-v1";
const char kBlobInfo[] = "puddle-blob-v1";
const char kBlobAad[] = "puddle-blob-v1";
const char kWrapAad[] = "puddle-history-wrap-v1\n";
const char kSealInfo[] = "puddle-history-key-v1";
const char kSecretInfo[] = "puddle-unlock-secret-v1";

/* HKDF-SHA256 with a salt of any bytes (pp_hkdf_sha256 takes a string). */
bool hkdf(const void *ikm, size_t ikm_len, const void *salt, size_t salt_len, const char *info, unsigned char *out, size_t outlen)
{
    EVP_KDF *kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
    EVP_KDF_CTX *ctx = kdf ? EVP_KDF_CTX_new(kdf) : NULL;
    bool ok = false;
    if (ctx) {
        static const unsigned char none = 0;
        OSSL_PARAM params[5];
        params[0] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char *)"SHA256", 0);
        params[1] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void *)ikm, ikm_len);
        params[2] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, salt_len ? (void *)salt : (void *)&none, salt_len);
        params[3] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void *)info, strlen(info));
        params[4] = OSSL_PARAM_construct_end();
        ok = EVP_KDF_derive(ctx, out, outlen, params) == 1;
    }
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    return ok;
}

/* ChaCha20-Poly1305: `len` bytes of `in` to `out`, which has room for len + 16 sealing (the tag after). */
bool aead(bool seal, const unsigned char key[32], const unsigned char nonce[12], const void *aad, size_t aad_len,
          const unsigned char *in, size_t len, unsigned char *out)
{
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int n = 0;
    bool ok = c && (seal ? EVP_EncryptInit_ex(c, EVP_chacha20_poly1305(), NULL, key, nonce)
                         : EVP_DecryptInit_ex(c, EVP_chacha20_poly1305(), NULL, key, nonce)) == 1;
    if (ok && aad_len)
        ok = (seal ? EVP_EncryptUpdate(c, NULL, &n, (const unsigned char *)aad, (int)aad_len)
                   : EVP_DecryptUpdate(c, NULL, &n, (const unsigned char *)aad, (int)aad_len)) == 1;
    if (ok && seal) {
        ok = (len == 0 || EVP_EncryptUpdate(c, out, &n, in, (int)len) == 1) && EVP_EncryptFinal_ex(c, out + len, &n) == 1 &&
             EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, PP_SEAL_TAG_LEN, out + len) == 1;
    } else if (ok) {
        if (len < PP_SEAL_TAG_LEN)
            ok = false;
        else {
            size_t body = len - PP_SEAL_TAG_LEN;
            ok = (body == 0 || EVP_DecryptUpdate(c, out, &n, in, (int)body) == 1) &&
                 EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, PP_SEAL_TAG_LEN, (void *)(in + body)) == 1 &&
                 EVP_DecryptFinal_ex(c, out + body, &n) == 1;
        }
    }
    EVP_CIPHER_CTX_free(c);
    return ok;
}

bool kind_ok(const char *kind)
{
    size_t n = kind ? strlen(kind) : 0;
    if (n == 0 || n > 32)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!(kind[i] >= 'a' && kind[i] <= 'z') && kind[i] != '-')
            return false;
    return true;
}

std::string wrap_aad(const char *kind, const char kid[PP_HISTORY_KID_LEN + 1])
{
    return std::string(kWrapAad) + kind + "\n" + kid;
}

} // namespace

/* ---- the history key ---- */

int pp_history_key_new(unsigned char hk[PP_HISTORY_KEY_LEN])
{
    return RAND_bytes(hk, PP_HISTORY_KEY_LEN) == 1 ? 0 : -1;
}

int pp_history_kid(const unsigned char hk[PP_HISTORY_KEY_LEN], char out[PP_HISTORY_KID_LEN + 1])
{
    unsigned char id[PP_HISTORY_KID_LEN / 2];
    if (!hkdf(hk, PP_HISTORY_KEY_LEN, NULL, 0, kKidInfo, id, sizeof id))
        return -1;
    pp_hex_encode(id, sizeof id, out);
    return 0;
}

int pp_copy_key(const unsigned char enc_sk[32], unsigned char key[PP_HISTORY_KEY_LEN])
{
    return pp_hkdf_sha256(enc_sk, 32, "", "puddle-copy-v1", key, PP_HISTORY_KEY_LEN);
}

int pp_copy_name(const unsigned char key[PP_HISTORY_KEY_LEN], char kind, const char *target, const char *body,
                 const void *plain, size_t len, char out[PP_COPY_NAME_LEN + 1])
{
    char lane[PP_ID_LEN + 1], content[PP_ID_LEN + 1], hash[65];
    if (kind < 'a' || kind > 'z')
        return -1;
    pp_sha256_hex(plain, len, hash);
    if (pp_history_tag(key, "copy-lane", (std::string(target) + "\n" + body).c_str(), lane) != 0 ||
        pp_history_tag(key, "copy-body", hash, content) != 0)
        return -1;
    snprintf(out, PP_COPY_NAME_LEN + 1, "%c.%.32s.%.32s", kind, lane, content);
    return 0;
}

int pp_history_tag(const unsigned char hk[PP_HISTORY_KEY_LEN], const char *kind, const char *name, char out[PP_ID_LEN + 1])
{
    if (!kind_ok(kind) || !name)
        return -1;
    unsigned char tk[32], mac[32];
    size_t ml = 0;
    std::string msg = std::string(kind) + "\n" + name;
    bool ok = hkdf(hk, PP_HISTORY_KEY_LEN, NULL, 0, kTagInfo, tk, sizeof tk) &&
              EVP_Q_mac(NULL, "HMAC", NULL, "SHA256", NULL, tk, sizeof tk, (const unsigned char *)msg.data(), msg.size(), mac, sizeof mac, &ml) != NULL &&
              ml == 32 && pp_base32_encode(mac, 32, out, PP_ID_LEN + 1) == PP_ID_LEN;
    OPENSSL_cleanse(tk, sizeof tk);
    return ok ? 0 : -1;
}

/* ---- blobs ---- */

int pp_blob_header(const unsigned char salt[PP_BLOB_SALT_LEN], unsigned char out[PP_BLOB_HEADER_LEN])
{
    memcpy(out, PP_BLOB_MAGIC, 4);
    out[4] = 1; /* version */
    out[5] = out[6] = out[7] = 0;
    memcpy(out + 8, salt, PP_BLOB_SALT_LEN);
    return 0;
}

int pp_blob_header_parse(const unsigned char *in, size_t len, unsigned char salt[PP_BLOB_SALT_LEN])
{
    if (len < PP_BLOB_HEADER_LEN || memcmp(in, PP_BLOB_MAGIC, 4) != 0 || in[4] != 1 || in[5] || in[6] || in[7])
        return -1;
    memcpy(salt, in + 8, PP_BLOB_SALT_LEN);
    return 0;
}

int pp_blob_key(const unsigned char hk[PP_HISTORY_KEY_LEN], const unsigned char salt[PP_BLOB_SALT_LEN], unsigned char key[32])
{
    return hkdf(hk, PP_HISTORY_KEY_LEN, salt, PP_BLOB_SALT_LEN, kBlobInfo, key, 32) ? 0 : -1;
}

int pp_blob_seal_frame(const unsigned char key[32], const unsigned char *nonce, const void *pt, size_t len, unsigned char *out)
{
    if (len > PP_FRAME_MAX)
        return -1;
    uint32_t n = (uint32_t)(12 + len + PP_SEAL_TAG_LEN);
    out[0] = (unsigned char)(n >> 24);
    out[1] = (unsigned char)(n >> 16);
    out[2] = (unsigned char)(n >> 8);
    out[3] = (unsigned char)n;
    if (nonce)
        memcpy(out + 4, nonce, 12);
    else if (RAND_bytes(out + 4, 12) != 1)
        return -1;
    return aead(true, key, out + 4, kBlobAad, sizeof kBlobAad - 1, (const unsigned char *)pt, len, out + 16) ? 0 : -1;
}

int pp_blob_open_frame(const unsigned char key[32], const unsigned char *in, size_t avail, size_t *frame_len, unsigned char *out,
                       size_t *out_len)
{
    if (avail < 4)
        return 1;
    uint32_t n = (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3];
    if (n < 12 + PP_SEAL_TAG_LEN || n > 12 + PP_FRAME_MAX + PP_SEAL_TAG_LEN)
        return -1;
    if (avail < 4 + (size_t)n)
        return 1; /* cut short: a write that never finished */
    size_t ct = n - 12;
    if (!aead(false, key, in + 4, kBlobAad, sizeof kBlobAad - 1, in + 16, ct, out))
        return -1;
    *frame_len = 4 + (size_t)n;
    *out_len = ct - PP_SEAL_TAG_LEN;
    return 0;
}

/* ---- wrapping the history key ---- */

int pp_wrap_history_key(const unsigned char kw[32], const char *kind, const unsigned char hk[PP_HISTORY_KEY_LEN], const unsigned char *nonce,
                        unsigned char out[PP_WRAP_LEN])
{
    char kid[PP_HISTORY_KID_LEN + 1];
    if (!kind_ok(kind) || pp_history_kid(hk, kid) != 0)
        return -1;
    if (nonce)
        memcpy(out, nonce, 12);
    else if (RAND_bytes(out, 12) != 1)
        return -1;
    std::string aad = wrap_aad(kind, kid);
    return aead(true, kw, out, aad.data(), aad.size(), hk, PP_HISTORY_KEY_LEN, out + 12) ? 0 : -1;
}

int pp_unwrap_history_key(const unsigned char kw[32], const char *kind, const char kid[PP_HISTORY_KID_LEN + 1],
                          const unsigned char in[PP_WRAP_LEN], unsigned char hk[PP_HISTORY_KEY_LEN])
{
    if (!kind_ok(kind) || !kid || strlen(kid) != PP_HISTORY_KID_LEN)
        return -1;
    std::string aad = wrap_aad(kind, kid);
    unsigned char got[PP_HISTORY_KEY_LEN];
    char check[PP_HISTORY_KID_LEN + 1];
    bool ok = aead(false, kw, in, aad.data(), aad.size(), in + 12, PP_HISTORY_KEY_LEN + PP_SEAL_TAG_LEN, got) &&
              pp_history_kid(got, check) == 0 && strcmp(check, kid) == 0;
    if (ok)
        memcpy(hk, got, PP_HISTORY_KEY_LEN);
    OPENSSL_cleanse(got, sizeof got);
    return ok ? 0 : -1;
}

int pp_seal_history_key(const unsigned char enc_pub[32], const unsigned char hk[PP_HISTORY_KEY_LEN], const unsigned char *sk_e,
                        unsigned char enc[PP_SEAL_ENC_LEN], unsigned char ct[PP_HISTORY_KEY_LEN + PP_SEAL_TAG_LEN])
{
    char kid[PP_HISTORY_KID_LEN + 1];
    if (pp_history_kid(hk, kid) != 0)
        return -1;
    std::string info = std::string(kSealInfo) + "\n" + kid;
    pp_hpke ctx;
    int rc = sk_e ? pp_hpke_sender_with(sk_e, enc_pub, info.data(), info.size(), enc, &ctx)
                  : pp_hpke_sender(enc_pub, info.data(), info.size(), enc, &ctx);
    if (rc == 0)
        rc = pp_hpke_seal(&ctx, NULL, 0, hk, PP_HISTORY_KEY_LEN, ct);
    OPENSSL_cleanse(&ctx, sizeof ctx);
    return rc == 0 ? 0 : -1;
}

int pp_open_history_key(const unsigned char enc[PP_SEAL_ENC_LEN], const unsigned char sk[32], const char kid[PP_HISTORY_KID_LEN + 1],
                        const unsigned char ct[PP_HISTORY_KEY_LEN + PP_SEAL_TAG_LEN], unsigned char hk[PP_HISTORY_KEY_LEN])
{
    if (!kid || strlen(kid) != PP_HISTORY_KID_LEN)
        return -1;
    std::string info = std::string(kSealInfo) + "\n" + kid;
    pp_hpke ctx;
    unsigned char got[PP_HISTORY_KEY_LEN];
    char check[PP_HISTORY_KID_LEN + 1];
    bool ok = pp_hpke_receiver(enc, sk, info.data(), info.size(), &ctx) == 0 &&
              pp_hpke_open(&ctx, NULL, 0, ct, PP_HISTORY_KEY_LEN + PP_SEAL_TAG_LEN, got) == 0 && pp_history_kid(got, check) == 0 &&
              strcmp(check, kid) == 0;
    if (ok)
        memcpy(hk, got, PP_HISTORY_KEY_LEN);
    OPENSSL_cleanse(&ctx, sizeof ctx);
    OPENSSL_cleanse(got, sizeof got);
    return ok ? 0 : -1;
}

/* ---- wrapping keys ---- */

int pp_passphrase_key(const char *passphrase, size_t len, const unsigned char salt[PP_UNLOCK_SALT_LEN], unsigned log2_n, unsigned r,
                      unsigned p, unsigned char kw[32])
{
    if (log2_n < 10 || log2_n > 22 || r < 1 || r > 32 || p < 1 || p > 16)
        return -1;
    uint64_t n = (uint64_t)1 << log2_n;
    uint64_t maxmem = 128 * (uint64_t)r * (n + p + 2) + (16u << 20); /* what scrypt needs, and room */
    return EVP_PBE_scrypt(passphrase, len, salt, PP_UNLOCK_SALT_LEN, n, r, p, maxmem, kw, 32) == 1 ? 0 : -1;
}

int pp_secret_key(const void *secret, size_t len, const unsigned char salt[PP_UNLOCK_SALT_LEN], unsigned char kw[32])
{
    return len >= 16 && hkdf(secret, len, salt, PP_UNLOCK_SALT_LEN, kSecretInfo, kw, 32) ? 0 : -1;
}
