#include "pool/event.hpp"

#include "base/json.h"

#include <openssl/rand.h>

#include <algorithm>
#include <cstring>

namespace puddle::pool {

const char *const EVENT_DOMAIN = "puddle-pool-event-v1\n";
const char *const INVITE_DOMAIN = "puddle-pool-invite-v1\n";

std::string json_str(const std::string &s)
{
    std::vector<char> buf(s.size() * 6 + 8);
    puddle_jw w;
    puddle_jw_init(&w, buf.data(), buf.size());
    puddle_jw_string_n(&w, s.data(), s.size());
    size_t n = puddle_jw_finish(&w);
    return std::string(buf.data(), n);
}

bool json_get_raw(const std::string &obj, const char *key, std::string *out)
{
    puddle_span v;
    if (puddle_json_member(obj.data(), obj.size(), key, &v) != 0)
        return false;
    out->assign(v.p, v.len);
    return true;
}

bool json_get(const std::string &obj, const char *key, std::string *out)
{
    puddle_span v;
    if (puddle_json_member(obj.data(), obj.size(), key, &v) != 0)
        return false;
    std::vector<char> buf(v.len + 1);
    if (puddle_json_string(v, buf.data(), buf.size()) != 0)
        return false;
    out->assign(buf.data());
    return true;
}

bool json_get_int(const std::string &obj, const char *key, int64_t *out)
{
    puddle_span v;
    return puddle_json_member(obj.data(), obj.size(), key, &v) == 0 && puddle_json_int64(v, out) == 0;
}

std::vector<std::string> json_items(const std::string &array)
{
    std::vector<std::string> out;
    puddle_span a{ array.data(), array.size() }, item;
    size_t cursor = 0;
    while (puddle_json_array_next(a, &cursor, &item) == 1)
        out.emplace_back(item.p, item.len);
    return out;
}

std::string b64(const unsigned char *p, size_t n)
{
    std::vector<char> buf((n + 2) / 3 * 4 + 1);
    size_t l = pp_base64_encode(p, n, buf.data(), buf.size());
    return std::string(buf.data(), l);
}

bool unb64_key(const std::string &s, Key *out)
{
    size_t n = 0;
    unsigned char buf[48];
    if (pp_base64_decode(s.c_str(), buf, sizeof buf, &n) != 0 || n != 32)
        return false;
    memcpy(out->data(), buf, 32);
    return true;
}

std::string sha256_hex(const std::string &s)
{
    char h[65];
    pp_sha256_hex(s.data(), s.size(), h);
    return h;
}

std::string random_hex(size_t bytes)
{
    std::vector<unsigned char> raw(bytes);
    if (RAND_bytes(raw.data(), (int)bytes) != 1)
        return "";
    std::vector<char> out(bytes * 2 + 1);
    pp_hex_encode(raw.data(), (unsigned)bytes, out.data());
    return out.data();
}

static std::string id_of(const std::string &s)
{
    unsigned char h[32];
    pp_sha256(s.data(), s.size(), h);
    char out[PP_ID_LEN + 1];
    pp_base32_encode(h, 32, out, sizeof out);
    return out;
}

std::string pool_id(const std::string &creator, int64_t ts, const std::string &nonce)
{
    return id_of("puddle-pool-v1\n" + creator + "\n" + std::to_string(ts) + "\n" + nonce);
}

std::string channel_id(const std::string &pool, int64_t ts, const std::string &nonce)
{
    return id_of("puddle-pool-channel-v1\n" + pool + "\n" + std::to_string(ts) + "\n" + nonce);
}

std::string node_id(const Key &pub)
{
    return id_of("puddle-pool-node-v1\n" + std::string((const char *)pub.data(), 32));
}

std::string sign_text(const Signer &s, const char *domain, const std::string &text)
{
    unsigned char sig[64];
    if (!s.sign || !s.sign(domain + text, sig))
        return "";
    char kid[65];
    pp_key_id(s.pub.data(), kid);
    return std::string(kid) + ":" + b64(sig, 64);
}

bool verify_text(const std::vector<Key> &keys, const char *domain, const std::string &text, const std::string &sig, int *which)
{
    if (sig.size() < 66 || sig.size() > 180 || sig[64] != ':')
        return false;
    unsigned char raw[72];
    size_t n = 0;
    if (pp_base64_decode(sig.c_str() + 65, raw, sizeof raw, &n) != 0 || n != 64)
        return false;
    std::string signed_text = domain + text, want = sig.substr(0, 64);
    for (size_t i = 0; i < keys.size(); i++) {
        char kid[65];
        pp_key_id(keys[i].data(), kid);
        if (want != kid)
            continue;
        if (which)
            *which = (int)i;
        return pp_ed25519_verify(keys[i].data(), signed_text.data(), signed_text.size(), raw) == 1;
    }
    return false;
}

bool chain_keys(const std::string &chain, const std::string &id, std::vector<Key> *signing, Key *encryption, uint64_t *seq)
{
    pp_chain_head head;
    char err[200];
    if (pp_chain_verify(chain.data(), chain.size(), id.c_str(), &head, err, sizeof err) != 0)
        return false;
    signing->clear();
    size_t at = 0;
    while (at < chain.size()) {
        size_t end = chain.find('\n', at);
        if (end == std::string::npos)
            end = chain.size();
        std::string line = chain.substr(at, end - at), record, key;
        Key k;
        if (json_get_raw(line, "record", &record) && json_get(record, "signing", &key) && unb64_key(key, &k))
            signing->push_back(k);
        at = end + 1;
    }
    memcpy(encryption->data(), head.enc_pub, 32);
    *seq = head.seq;
    return !signing->empty();
}

bool parse_event(const std::string &text, const std::string &sig, Event *out)
{
    if (text.empty() || text.size() > EVENT_MAX || text.find('\n') != std::string::npos ||
        !puddle_json_valid_object(text.data(), text.size()))
        return false;
    Event e;
    e.text = text;
    e.sig = sig;
    if (!json_get(text, "type", &e.type) || !json_get(text, "chat", &e.log) || !json_get(text, "pool", &e.pool) ||
        !json_get(text, "sender", &e.sender) || !json_get_int(text, "ts", &e.ts))
        return false;
    if (!pp_id_valid(e.log.c_str()) || !pp_id_valid(e.pool.c_str()) || !pp_id_valid(e.sender.c_str()) ||
        e.ts < 946684800000LL || e.ts >= 4102444800000LL)
        return false;
    e.id = sha256_hex(text);
    *out = std::move(e);
    return true;
}

std::string build_event(const std::string &type, const std::string &pool, const std::string &log, const std::string &sender,
                        int64_t ts, const std::string &fields)
{
    return "{\"type\":" + json_str(type) + ",\"chat\":\"" + log + "\",\"pool\":\"" + pool + "\",\"sender\":\"" + sender +
           "\",\"ts\":" + std::to_string(ts) + fields + "}";
}

static std::string b32(const std::string &s)
{
    std::vector<char> out(s.size() * 2 + 8);
    size_t n = pp_base32_encode((const unsigned char *)s.data(), s.size(), out.data(), out.size());
    return std::string(out.data(), n);
}

/* any length, unlike pp_base32_decode, which wants to know it */
static bool unb32(const std::string &s, std::string *out)
{
    size_t n = s.size() * 5 / 8;
    std::vector<unsigned char> buf(n + 1);
    if (!n || n > 4096 || pp_base32_decode(s.c_str(), buf.data(), n) != 0)
        return false;
    out->assign((const char *)buf.data(), n);
    return true;
}

static std::string key32(const Key &k)
{
    return b32(std::string((const char *)k.data(), 32));
}

static bool unkey32(const std::string &s, Key *out)
{
    return s.size() == PP_ID_LEN && pp_base32_decode(s.c_str(), out->data(), 32) == 0;
}

std::string format_link(const Link &l)
{
    std::string s = "pool://" + l.seeder.address + "?pool=" + l.pool + "&seed=" + l.seeder.id + "&key=" + key32(l.seeder.sign) +
                    "&k=" + key32(l.seeder.seal);
    if (!l.invite.empty())
        s += "&invite=" + b32(l.invite_sig + "\n" + l.invite);
    if (l.has_key)
        s += "&c=" + key32(l.content);
    return s;
}

bool parse_link(const std::string &given, Link *out)
{
    const std::string text = given.find("://") == std::string::npos ? "pool://" + given : given; /* may be left off */
    if (text.size() > 8192 || text.compare(0, 7, "pool://") != 0)
        return false;
    size_t q = text.find('?');
    if (q == std::string::npos)
        return false;
    Link l;
    l.seeder.address = text.substr(7, q - 7);
    size_t at = q + 1;
    bool key = false, seal = false;
    while (at < text.size()) {
        size_t end = text.find('&', at);
        if (end == std::string::npos)
            end = text.size();
        std::string part = text.substr(at, end - at);
        at = end + 1;
        size_t eq = part.find('=');
        if (eq == std::string::npos)
            return false;
        std::string name = part.substr(0, eq), value = part.substr(eq + 1), plain;
        if (name == "pool")
            l.pool = value;
        else if (name == "seed")
            l.seeder.id = value;
        else if (name == "key")
            key = unkey32(value, &l.seeder.sign);
        else if (name == "k")
            seal = unkey32(value, &l.seeder.seal);
        else if (name == "invite") {
            if (!unb32(value, &plain))
                return false;
            size_t nl = plain.find('\n');
            if (nl == std::string::npos)
                return false;
            l.invite_sig = plain.substr(0, nl);
            l.invite = plain.substr(nl + 1);
        } else if (name == "c") {
            l.has_key = unkey32(value, &l.content);
            if (!l.has_key)
                return false;
        } else
            return false;
    }
    if (l.seeder.address.empty() || !pp_id_valid(l.pool.c_str()) || !pp_id_valid(l.seeder.id.c_str()) || !key || !seal)
        return false;
    *out = std::move(l);
    return true;
}

bool location_ok(const std::string &l)
{
    auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    if (l.size() < 2 || !upper(l[0]) || !upper(l[1]))
        return false;
    if (l.size() == 2)
        return true;
    if (l.size() < 4 || l.size() > 6 || l[2] != '-')
        return false;
    return std::all_of(l.begin() + 3, l.end(), [&](char c) { return upper(c) || (c >= '0' && c <= '9'); });
}

bool voice_choice_ok(const std::string &c)
{
    return c.empty() || location_ok(c) || pp_id_valid(c.c_str());
}

bool voice_matches(const std::string &choice, const std::string &server, const std::string &location)
{
    if (choice.empty())
        return true;
    if (choice.size() == 2)
        return location.compare(0, 2, choice) == 0;
    return choice == location || choice == server;
}

} // namespace puddle::pool
