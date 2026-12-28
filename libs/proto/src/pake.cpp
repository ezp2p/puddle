/* SPAKE2-P256-SHA256-HKDF-HMAC as RFC 9382 writes it (spec/15), on OpenSSL's group arithmetic. */
#include "puddle_proto.h"

#include <string.h>

#include <memory>
#include <string>

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>

namespace {

/* RFC 9382, section 6: the two points nobody knows a logarithm of */
const unsigned char M[33] = { 0x02, 0x88, 0x6e, 0x2f, 0x97, 0xac, 0xe4, 0x6e, 0x55, 0xba, 0x9d, 0xd7, 0x24, 0x25, 0x79, 0xf2, 0x99,
                              0x3b, 0x64, 0xe1, 0x6e, 0xf3, 0xdc, 0xab, 0x95, 0xaf, 0xd4, 0x97, 0x33, 0x3d, 0x8f, 0xa1, 0x2f };
const unsigned char N[33] = { 0x03, 0xd8, 0xbb, 0xd6, 0xc6, 0x39, 0xc6, 0x29, 0x37, 0xb0, 0x4d, 0x99, 0x7f, 0x38, 0xc3, 0x77, 0x07,
                              0x19, 0xc6, 0x29, 0xd7, 0x01, 0x4d, 0x49, 0xa2, 0x4b, 0x4f, 0x98, 0xba, 0xa1, 0x29, 0x2b, 0x49 };

struct Free {
    void operator()(EC_GROUP *g) const { EC_GROUP_free(g); }
    void operator()(EC_POINT *p) const { EC_POINT_clear_free(p); }
    void operator()(BIGNUM *n) const { BN_clear_free(n); }
    void operator()(BN_CTX *c) const { BN_CTX_free(c); }
    void operator()(EVP_CIPHER_CTX *c) const { EVP_CIPHER_CTX_free(c); }
};
template <class T> using Own = std::unique_ptr<T, Free>;
using Point = Own<EC_POINT>;
using Num = Own<BIGNUM>;

struct Curve {
    Own<EC_GROUP> g{ EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1) };
    Own<BN_CTX> ctx{ BN_CTX_new() };
    bool ok() const { return g && ctx; }
    Point point() const { return Point(EC_POINT_new(g.get())); }
    bool read(EC_POINT *p, const unsigned char *in, size_t len) const
    {
        return EC_POINT_oct2point(g.get(), p, in, len, ctx.get()) == 1 && !EC_POINT_is_at_infinity(g.get(), p); /* on the curve */
    }
    bool write(const EC_POINT *p, unsigned char out[PP_PAKE_SHARE_LEN]) const
    {
        return !EC_POINT_is_at_infinity(g.get(), p) &&
               EC_POINT_point2oct(g.get(), p, POINT_CONVERSION_UNCOMPRESSED, out, PP_PAKE_SHARE_LEN, ctx.get()) == PP_PAKE_SHARE_LEN;
    }
};

Num number(const unsigned char in[32])
{
    Num n(BN_bin2bn(in, 32, nullptr));
    if (n)
        BN_set_flags(n.get(), BN_FLG_CONSTTIME);
    return n;
}

/* len(s) as eight little-endian bytes, then s */
void add(std::string &tt, const void *p, size_t len)
{
    for (int i = 0; i < 8; i++)
        tt += (char)((uint64_t)len >> (8 * i));
    tt.append((const char *)p, len);
}

bool gcm(bool sealing, const unsigned char ke[16], const unsigned char *in, size_t len, unsigned char *out, unsigned char tag[16])
{
    unsigned char key[32];
    static const unsigned char nonce[12] = { 0 }; /* the key is new each exchange and seals one message */
    if (len > 1 << 20 || pp_hkdf_sha256(ke, 16, "puddle-join-v1", "invite", key, sizeof key) != 0)
        return false;
    Own<EVP_CIPHER_CTX> c(EVP_CIPHER_CTX_new());
    int n = 0, m = 0;
    bool ok = c && EVP_CipherInit_ex(c.get(), EVP_aes_256_gcm(), nullptr, key, nonce, sealing) == 1 &&
              EVP_CipherUpdate(c.get(), out, &n, in, (int)len) == 1 &&
              (sealing || EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_GCM_SET_TAG, 16, tag) == 1) &&
              EVP_CipherFinal_ex(c.get(), out + n, &m) == 1 &&
              (!sealing || EVP_CIPHER_CTX_ctrl(c.get(), EVP_CTRL_GCM_GET_TAG, 16, tag) == 1);
    OPENSSL_cleanse(key, sizeof key);
    return ok;
}

} // namespace

extern "C" {

int pp_pake_password(const char *passphrase, unsigned char w[32])
{
    unsigned char wide[40]; /* 64 bits past the order, so that mod leaves no bias to speak of */
    Curve c;
    static const unsigned char salt[] = "puddle-join-v1";
    if (!c.ok() || !passphrase || !*passphrase ||
        EVP_PBE_scrypt(passphrase, strlen(passphrase), salt, sizeof salt - 1, 1 << 15, 8, 1, 64 << 20, wide, sizeof wide) != 1)
        return -1;
    Num h(BN_bin2bn(wide, sizeof wide, nullptr)), r(BN_new());
    OPENSSL_cleanse(wide, sizeof wide);
    if (!h || !r || BN_mod(r.get(), h.get(), EC_GROUP_get0_order(c.g.get()), c.ctx.get()) != 1)
        return -1;
    return BN_bn2binpad(r.get(), w, 32) == 32 ? 0 : -1;
}

int pp_pake_scalar(unsigned char scalar[32])
{
    Curve c;
    Num n(BN_new());
    if (!c.ok() || !n)
        return -1;
    do {
        if (BN_priv_rand_range(n.get(), EC_GROUP_get0_order(c.g.get())) != 1)
            return -1;
    } while (BN_is_zero(n.get()));
    return BN_bn2binpad(n.get(), scalar, 32) == 32 ? 0 : -1;
}

int pp_pake_share(int server, const unsigned char w[32], const unsigned char scalar[32], unsigned char share[PP_PAKE_SHARE_LEN])
{
    Curve c;
    if (!c.ok())
        return -1;
    Num wn = number(w), x = number(scalar);
    Point mask = c.point(), wm = c.point(), xp = c.point(), out = c.point();
    /* one point to a multiplication: OpenSSL does those in constant time */
    if (!wn || !x || !mask || !wm || !xp || !out || !c.read(mask.get(), server ? N : M, sizeof M) ||
        !EC_POINT_mul(c.g.get(), wm.get(), nullptr, mask.get(), wn.get(), c.ctx.get()) ||
        !EC_POINT_mul(c.g.get(), xp.get(), x.get(), nullptr, nullptr, c.ctx.get()) ||
        !EC_POINT_add(c.g.get(), out.get(), wm.get(), xp.get(), c.ctx.get()))
        return -1;
    return c.write(out.get(), share) ? 0 : -1;
}

int pp_pake_finish(int server, const unsigned char w[32], const unsigned char scalar[32], const unsigned char mine[PP_PAKE_SHARE_LEN],
                   const unsigned char theirs[PP_PAKE_SHARE_LEN], const char *id_client, const char *id_server, pp_pake_keys *out)
{
    Curve c;
    if (!c.ok() || theirs[0] != 0x04)
        return -1;
    Num wn = number(w), x = number(scalar);
    Point mask = c.point(), wm = c.point(), y = c.point(), k = c.point();
    unsigned char kb[PP_PAKE_SHARE_LEN];
    /* K = x * (theirs - w * their mask) */
    if (!wn || !x || !mask || !wm || !y || !k || !c.read(mask.get(), server ? M : N, sizeof M) ||
        !c.read(y.get(), theirs, PP_PAKE_SHARE_LEN) ||
        !EC_POINT_mul(c.g.get(), wm.get(), nullptr, mask.get(), wn.get(), c.ctx.get()) ||
        !EC_POINT_invert(c.g.get(), wm.get(), c.ctx.get()) || !EC_POINT_add(c.g.get(), y.get(), y.get(), wm.get(), c.ctx.get()) ||
        !EC_POINT_mul(c.g.get(), k.get(), nullptr, y.get(), x.get(), c.ctx.get()) || !c.write(k.get(), kb))
        return -1;

    std::string tt;
    add(tt, id_client, strlen(id_client));
    add(tt, id_server, strlen(id_server));
    add(tt, server ? theirs : mine, PP_PAKE_SHARE_LEN);
    add(tt, server ? mine : theirs, PP_PAKE_SHARE_LEN);
    add(tt, kb, sizeof kb);
    add(tt, w, 32);
    unsigned char h[32], kc[32];
    pp_sha256(tt.data(), tt.size(), h);
    memcpy(out->ke, h, 16);
    unsigned len = 0;
    bool ok = pp_hkdf_sha256(h + 16, 16, "", "ConfirmationKeys", kc, sizeof kc) == 0 &&
              HMAC(EVP_sha256(), kc, 16, (const unsigned char *)tt.data(), tt.size(), out->ca, &len) &&
              HMAC(EVP_sha256(), kc + 16, 16, (const unsigned char *)tt.data(), tt.size(), out->cb, &len);
    OPENSSL_cleanse(&tt[0], tt.size());
    OPENSSL_cleanse(h, sizeof h);
    OPENSSL_cleanse(kc, sizeof kc);
    OPENSSL_cleanse(kb, sizeof kb);
    return ok ? 0 : -1;
}

int pp_pake_seal(const unsigned char ke[16], const void *in, size_t len, unsigned char *out)
{
    return gcm(true, ke, (const unsigned char *)in, len, out, out + len) ? 0 : -1;
}

int pp_pake_open(const unsigned char ke[16], const void *in, size_t len, unsigned char *out)
{
    if (len < 16)
        return -1;
    unsigned char tag[16];
    memcpy(tag, (const unsigned char *)in + len - 16, 16);
    return gcm(false, ke, (const unsigned char *)in, len - 16, out, tag) ? 0 : -1;
}

} // extern "C"
