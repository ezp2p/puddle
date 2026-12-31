#include "pool/crypt.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <cstring>
#include <vector>

namespace puddle::pool {

static constexpr size_t BOX_LEN = PP_SEAL_ENC_LEN + 32 + PP_SEAL_TAG_LEN;

std::string key_id(const Key &k)
{
    unsigned char out[32];
    char hex[65];
    if (pp_hkdf_sha256(k.data(), 32, "puddle-pool-key-id", "", out, sizeof out) != 0)
        return "";
    pp_hex_encode(out, 32, hex);
    return hex;
}

bool new_key(Key *k)
{
    return RAND_bytes(k->data(), 32) == 1;
}

static bool content_key(const Key &k, const std::string &context, Key *out)
{
    return pp_hkdf_sha256(k.data(), 32, "puddle-pool-content-v1", context.c_str(), out->data(), 32) == 0;
}

std::string seal_text(const Key &k, const std::string &context, const std::string &plain)
{
    Key ck;
    if (plain.size() > PP_FRAME_MAX || !content_key(k, context, &ck))
        return "";
    std::vector<unsigned char> out(plain.size() + PP_FRAME_OVERHEAD);
    if (pp_blob_seal_frame(ck.data(), NULL, plain.data(), plain.size(), out.data()) != 0)
        return "";
    return b64(out.data(), out.size());
}

bool open_text(const Key &k, const std::string &context, const std::string &sealed, std::string *plain)
{
    Key ck;
    std::vector<unsigned char> in(sealed.size() + 4), out(PP_FRAME_MAX);
    size_t n = 0, frame = 0, len = 0;
    if (pp_base64_decode(sealed.c_str(), in.data(), in.size(), &n) != 0 || !content_key(k, context, &ck) ||
        pp_blob_open_frame(ck.data(), in.data(), n, &frame, out.data(), &len) != 0 || frame != n)
        return false;
    plain->assign((const char *)out.data(), len);
    return true;
}

std::string content_context(const std::string &pool, const std::string &log, const std::string &sender, int64_t ts)
{
    return pool + "\n" + log + "\n" + sender + "\n" + std::to_string(ts);
}

std::string box_info(const std::string &pool, const std::string &kid)
{
    return "puddle-pool-key-v1\n" + pool + "\n" + kid;
}

std::string box_key(const Key &to, const std::string &pool, const Key &k)
{
    std::string info = box_info(pool, key_id(k));
    unsigned char out[BOX_LEN];
    pp_hpke h;
    if (pp_hpke_sender(to.data(), info.data(), info.size(), out, &h) != 0 ||
        pp_hpke_seal(&h, NULL, 0, k.data(), 32, out + PP_SEAL_ENC_LEN) != 0)
        return "";
    return b64(out, sizeof out);
}

bool box_parts(const std::string &box, unsigned char enc[32], unsigned char ct[48])
{
    unsigned char in[BOX_LEN + 8];
    size_t n = 0;
    if (pp_base64_decode(box.c_str(), in, sizeof in, &n) != 0 || n != BOX_LEN)
        return false;
    memcpy(enc, in, 32);
    memcpy(ct, in + 32, 48);
    return true;
}

std::string voice_context(const std::string &pool, const std::string &channel, const std::string &sender)
{
    return pool + "\n" + channel + "\n" + sender;
}

static bool frame_key(const Key &k, const std::string &context, const unsigned char salt[VOICE_SALT_LEN], Key *out)
{
    char hex[2 * VOICE_SALT_LEN + 1];
    pp_hex_encode(salt, VOICE_SALT_LEN, hex);
    return pp_hkdf_sha256(k.data(), 32, "puddle-pool-voice-v1", (context + "\n" + hex).c_str(), out->data(), 32) == 0;
}

/* ChaCha20-Poly1305 with the counter as the nonce and `kind` as what is checked beside it. `tag` is made, or checked. */
static bool frame_cipher(bool seal, const Key &k, uint32_t counter, char kind, const unsigned char *in, size_t len,
                         unsigned char *out, unsigned char tag[16])
{
    unsigned char nonce[12] = { 0 };
    for (int i = 0; i < 4; i++)
        nonce[8 + i] = (unsigned char)(counter >> (24 - 8 * i));
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int n = 0, last = 0;
    bool ok = c && EVP_CipherInit_ex(c, EVP_chacha20_poly1305(), NULL, k.data(), nonce, seal ? 1 : 0) == 1 &&
              EVP_CipherUpdate(c, NULL, &n, (const unsigned char *)&kind, 1) == 1 &&
              EVP_CipherUpdate(c, out, &n, in, (int)len) == 1 &&
              (seal || EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, tag) == 1) && EVP_CipherFinal_ex(c, out + n, &last) == 1 &&
              (!seal || EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, tag) == 1);
    EVP_CIPHER_CTX_free(c);
    return ok;
}

std::string voice_seal(const Key &k, const std::string &context, const unsigned char salt[VOICE_SALT_LEN], uint32_t counter,
                       char kind, const unsigned char *data, size_t len)
{
    Key fk;
    const std::string kid = key_id(k);
    std::string out(len + VOICE_OVERHEAD, '\0');
    unsigned char *p = (unsigned char *)out.data();
    if (!len || kid.size() != 64 || !frame_key(k, context, salt, &fk) || !frame_cipher(true, fk, counter, kind, data, len, p, p + len))
        return "";
    p += len + 16;
    for (int i = 0; i < 4; i++)
        *p++ = (unsigned char)(counter >> (24 - 8 * i));
    memcpy(p, salt, VOICE_SALT_LEN);
    if (pp_hex_decode(kid.substr(0, 2 * VOICE_KID_LEN).c_str(), p + VOICE_SALT_LEN, VOICE_KID_LEN) != 0)
        return "";
    return out;
}

std::string voice_kid(const unsigned char *sealed, size_t len)
{
    if (len <= VOICE_OVERHEAD)
        return "";
    char hex[2 * VOICE_KID_LEN + 1];
    pp_hex_encode(sealed + len - VOICE_KID_LEN, VOICE_KID_LEN, hex);
    return hex;
}

bool voice_open(const Key &k, const std::string &context, char kind, const unsigned char *sealed, size_t len, std::string *out)
{
    if (len <= VOICE_OVERHEAD)
        return false;
    const size_t n = len - VOICE_OVERHEAD;
    const unsigned char *p = sealed + n + 16;
    uint32_t counter = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    unsigned char tag[16];
    memcpy(tag, sealed + n, 16);
    Key fk;
    out->assign(n, '\0');
    return frame_key(k, context, p + 4, &fk) && frame_cipher(false, fk, counter, kind, sealed, n, (unsigned char *)out->data(), tag);
}

std::string voice_video_wrap(const std::string &sealed, bool key_frame)
{
    std::string out("\x00\x00\x00\x01", 4);
    out += key_frame ? '\x65' : '\x61';
    int zeros = 0;
    for (unsigned char c : sealed) {
        if (zeros >= 2 && c <= 3) {
            out += '\x03';
            zeros = 0;
        }
        out += (char)c;
        zeros = c ? 0 : zeros + 1;
    }
    out += '\x80';
    return out;
}

bool voice_video_unwrap(const unsigned char *unit, size_t len, std::string *sealed)
{
    /* a start code of three or four bytes, the type, the body, the last byte */
    size_t at = 0;
    while (at < len && !unit[at])
        at++;
    if (at < 2 || at >= len || unit[at] != 1 || len - at < 4 || unit[len - 1] != 0x80)
        return false;
    sealed->clear();
    int zeros = 0;
    for (size_t i = at + 2; i + 1 < len; i++) {
        unsigned char c = unit[i];
        if (zeros >= 2 && c == 3) {
            zeros = 0;
            continue;
        }
        *sealed += (char)c;
        zeros = c ? 0 : zeros + 1;
    }
    return true;
}

bool h264_key_frame(const unsigned char *au, size_t len)
{
    for (size_t i = 0; i + 3 < len; i++)
        if (!au[i] && !au[i + 1] && au[i + 2] == 1) {
            int type = au[i + 3] & 0x1f;
            if (type == 5 || type == 7)
                return true;
            i += 2;
        }
    return false;
}

} // namespace puddle::pool
