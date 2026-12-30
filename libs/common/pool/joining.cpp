#include "pool/joining.hpp"

#include <puddle_proto.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <cstring>

namespace puddle::pool {
namespace {

constexpr int64_t ATTEMPT_MS = 60000;
const char ALPHABET[] = "0123456789abcdefghjkmnpqrstvwxyz"; /* 32: no i, l, o, u */

std::string hex(const unsigned char *p, size_t n)
{
    std::string out(2 * n + 1, '\0');
    pp_hex_encode(p, (unsigned)n, out.data());
    out.resize(2 * n);
    return out;
}

bool unhex(const std::string &s, unsigned char *out, size_t n)
{
    return s.size() == 2 * n && pp_hex_decode(s.c_str(), out, n) == 0;
}

bool member_hex(const std::string &obj, const char *key, unsigned char *out, size_t n)
{
    std::string s;
    return json_get(obj, key, &s) && unhex(s, out, n);
}

/* each element of an array of strings, unquoted (ours are hex) */
std::vector<std::string> strings(const std::string &obj, const char *key)
{
    std::string raw;
    std::vector<std::string> out;
    if (!json_get_raw(obj, key, &raw))
        return out;
    for (const std::string &item : json_items(raw))
        out.push_back(item.size() >= 2 && item.front() == '"' ? item.substr(1, item.size() - 2) : "");
    return out;
}

} // namespace

std::string join_record_text(const JoinRecord &r)
{
    return "{\"pool\":" + json_str(r.pool) + ",\"w\":\"" + hex(r.w.data(), 32) + "\",\"hint\":" + json_str(r.hint) +
           ",\"expires\":" + std::to_string(r.expires) + ",\"once\":" + (r.once ? "1" : "0") + "}";
}

bool parse_join_record(const std::string &text, JoinRecord *out)
{
    int64_t once = 0;
    if (!json_get(text, "pool", &out->pool) || !member_hex(text, "w", out->w.data(), 32) || !json_get(text, "hint", &out->hint) ||
        !json_get_int(text, "expires", &out->expires) || !json_get_int(text, "once", &once))
        return false;
    out->once = once != 0;
    return true;
}

bool join_password(const std::string &passphrase, Key *w)
{
    return pp_pake_password(passphrase.c_str(), w->data()) == 0;
}

std::string join_code()
{
    unsigned char r[12];
    if (RAND_bytes(r, sizeof r) != 1)
        return "";
    std::string out;
    for (size_t i = 0; i < sizeof r; i++) {
        if (i && i % 4 == 0)
            out += '-';
        out += ALPHABET[r[i] & 31];
    }
    return out;
}

std::string join_hint(const std::string &p)
{
    if (p.size() != 14)
        return "";
    for (size_t i = 0; i < p.size(); i++)
        if (i == 4 || i == 9 ? p[i] != '-' : !p[i] || !strchr(ALPHABET, p[i]))
            return "";
    return p.substr(0, 4);
}

std::string JoinServer::start(const std::string &body, const Records &records, int64_t now_ms)
{
    unsigned char pa[PP_PAKE_SHARE_LEN];
    std::string hint;
    if (!member_hex(body, "pa", pa, sizeof pa) || !json_get(body, "hint", &hint))
        return "";
    Attempt a;
    a.expires = now_ms + ATTEMPT_MS;
    std::string shares;
    /* the code meant, if one was, then the passphrases */
    for (int codes = 1; codes >= 0; codes--)
        for (const auto &[id, r] : records) {
            if (a.offers.size() >= JOIN_OFFERS || r.hint.empty() == (codes == 1) || (codes && r.hint != hint) ||
                (r.expires && r.expires < now_ms))
                continue;
            unsigned char y[32], pb[PP_PAKE_SHARE_LEN];
            pp_pake_keys k;
            if (pp_pake_scalar(y) != 0 || pp_pake_share(1, r.w.data(), y, pb) != 0 ||
                pp_pake_finish(1, r.w.data(), y, pb, pa, PP_JOIN_ID_CLIENT, PP_JOIN_ID_SERVER, &k) != 0)
                return "";
            OPENSSL_cleanse(y, sizeof y);
            Offer o{ id, r, {}, {}, {} };
            memcpy(o.ca, k.ca, sizeof o.ca);
            memcpy(o.cb, k.cb, sizeof o.cb);
            memcpy(o.ke, k.ke, sizeof o.ke);
            a.offers.push_back(o);
            shares += (shares.empty() ? "\"" : ",\"") + hex(pb, sizeof pb) + "\"";
        }
    if (a.offers.empty())
        return "";
    std::string s = random_hex(16);
    std::lock_guard<std::mutex> hold(mu_);
    for (auto it = attempts_.begin(); it != attempts_.end();)
        it = it->second.expires < now_ms ? attempts_.erase(it) : std::next(it);
    attempts_[s] = std::move(a);
    return "{\"s\":\"" + s + "\",\"offers\":[" + shares + "]}";
}

std::string JoinServer::finish(const std::string &body, int64_t now_ms,
                               const std::function<std::string(const std::string &, const JoinRecord &)> &invite)
{
    std::string s;
    if (!json_get(body, "s", &s))
        return "";
    Attempt a;
    {
        std::lock_guard<std::mutex> hold(mu_);
        auto it = attempts_.find(s);
        if (it == attempts_.end())
            return "";
        a = std::move(it->second);
        attempts_.erase(it); /* one go each, right or wrong */
    }
    if (a.expires < now_ms)
        return "";
    std::vector<std::string> proofs = strings(body, "proofs");
    for (size_t i = 0; i < a.offers.size() && i < proofs.size(); i++) {
        const Offer &o = a.offers[i];
        unsigned char ca[32];
        if (!unhex(proofs[i], ca, sizeof ca) || CRYPTO_memcmp(ca, o.ca, sizeof ca) != 0)
            continue;
        std::string link = invite(o.id, o.record);
        std::vector<unsigned char> sealed(link.size() + 16);
        if (link.empty() || pp_pake_seal(o.ke, link.data(), link.size(), sealed.data()) != 0)
            return "";
        return "{\"offer\":" + std::to_string(i) + ",\"cb\":\"" + hex(o.cb, sizeof o.cb) + "\",\"invite\":\"" +
               hex(sealed.data(), sealed.size()) + "\"}";
    }
    return "";
}

JoinClient::~JoinClient()
{
    OPENSSL_cleanse(w_.data(), w_.size());
    OPENSSL_cleanse(x_.data(), x_.size());
}

bool JoinClient::begin(const std::string &passphrase, std::string *start_body)
{
    unsigned char pa[PP_PAKE_SHARE_LEN];
    if (!join_password(passphrase, &w_) || pp_pake_scalar(x_.data()) != 0 || pp_pake_share(0, w_.data(), x_.data(), pa) != 0)
        return false;
    pa_ = hex(pa, sizeof pa);
    *start_body = "{\"pa\":\"" + pa_ + "\",\"hint\":\"" + join_hint(passphrase) + "\"}";
    return true;
}

bool JoinClient::answer(const std::string &start_reply, std::string *finish_body)
{
    std::string s, proofs;
    unsigned char pa[PP_PAKE_SHARE_LEN];
    std::vector<std::string> shares = strings(start_reply, "offers");
    if (!json_get(start_reply, "s", &s) || shares.empty() || shares.size() > JOIN_OFFERS || !unhex(pa_, pa, sizeof pa))
        return false;
    offers_.clear();
    for (const std::string &share : shares) {
        unsigned char pb[PP_PAKE_SHARE_LEN];
        pp_pake_keys k;
        if (!unhex(share, pb, sizeof pb) ||
            pp_pake_finish(0, w_.data(), x_.data(), pa, pb, PP_JOIN_ID_CLIENT, PP_JOIN_ID_SERVER, &k) != 0)
            return false;
        Offer o;
        memcpy(o.cb, k.cb, sizeof o.cb);
        memcpy(o.ke, k.ke, sizeof o.ke);
        offers_.push_back(o);
        proofs += (proofs.empty() ? "\"" : ",\"") + hex(k.ca, sizeof k.ca) + "\"";
    }
    *finish_body = "{\"s\":" + json_str(s) + ",\"proofs\":[" + proofs + "]}";
    return true;
}

bool JoinClient::invite(const std::string &finish_reply, std::string *link)
{
    int64_t i = -1;
    unsigned char cb[32];
    std::string sealed_hex;
    if (!json_get_int(finish_reply, "offer", &i) || i < 0 || (size_t)i >= offers_.size() || !member_hex(finish_reply, "cb", cb, 32) ||
        !json_get(finish_reply, "invite", &sealed_hex) || sealed_hex.size() % 2 || sealed_hex.size() < 34)
        return false;
    const Offer &o = offers_[(size_t)i];
    std::vector<unsigned char> sealed(sealed_hex.size() / 2);
    if (CRYPTO_memcmp(cb, o.cb, 32) != 0 || !unhex(sealed_hex, sealed.data(), sealed.size()))
        return false;
    link->assign(sealed.size() - 16, '\0');
    return pp_pake_open(o.ke, sealed.data(), sealed.size(), (unsigned char *)link->data()) == 0;
}

} // namespace puddle::pool
