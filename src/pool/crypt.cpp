#include "pool/crypt.hpp"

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

} // namespace puddle::pool
