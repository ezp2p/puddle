#include "federation/join.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/json.h"
#include "core/devices.h"
#include "core/identity.h"
#include "core/link.h"
#include "http/client.h"

#include <openssl/crypto.h>

#include <string>
#include <vector>

#include <stdio.h>
#include <string.h>

struct puddle_join {
    puddle_address addr;
    std::string where;                    /* as the link wrote it */
    std::string header;                   /* names the device that made the link, for a Levee with several attached */
    char puddle[PUDDLE_USER_ID_LEN + 1];  /* whose it is */
    unsigned char seal[32];               /* what requests are sealed to, from the link */
    unsigned char sign[32];               /* from the chain it answered with: its receipts are checked against this */
    puddle_devkey key;
    int refused; /* polls in a row answered 404 */
};

namespace {

/* puddle-pair://<address>?id=<user id>&k=<sealing key>&secret=<32 hex> */
bool parse(const std::string &link, puddle_join *j, std::string &secret)
{
    const std::string scheme = "puddle-pair://";
    size_t start = link.find_first_not_of(" \t\r\n"), end = link.find_last_not_of(" \t\r\n");
    if (start == std::string::npos)
        return false;
    std::string s = link.substr(start, end - start + 1);
    size_t q = s.find('?');
    if (s.compare(0, scheme.size(), scheme) != 0 || q == std::string::npos)
        return false;
    j->where = s.substr(scheme.size(), q - scheme.size());
    std::string id, k;
    for (size_t at = q + 1; at < s.size();) {
        size_t amp = s.find('&', at), stop = amp == std::string::npos ? s.size() : amp;
        std::string part = s.substr(at, stop - at);
        if (part.compare(0, 3, "id=") == 0)
            id = part.substr(3);
        else if (part.compare(0, 2, "k=") == 0)
            k = part.substr(2);
        else if (part.compare(0, 7, "secret=") == 0)
            secret = part.substr(7);
        else if (part.compare(0, 2, "d=") == 0 && part.size() == 18 && part.find_first_not_of("0123456789abcdef", 2) == std::string::npos)
            j->header = "X-Puddle-To-Device: " + part.substr(2) + "\r\n";
        at = stop + 1;
    }
    if (!puddle_id_valid(id.c_str()) || secret.size() != PUDDLE_PAIR_SECRET_LEN ||
        secret.find_first_not_of("0123456789abcdef") != std::string::npos || k.size() != PUDDLE_LINK_KEY_LEN ||
        puddle_base32_decode(k.c_str(), j->seal, 32) != 0 || puddle_address_parse(j->where.c_str(), &j->addr) != 0)
        return false;
    snprintf(j->puddle, sizeof j->puddle, "%s", id.c_str());
    return true;
}

std::string str_member(const std::string &json, const char *key, size_t cap)
{
    puddle_span v;
    std::vector<char> out(cap);
    if (puddle_json_member(json.data(), json.size(), key, &v) != 0 || puddle_json_string(v, out.data(), cap) != 0)
        return "";
    std::string s = out.data();
    OPENSSL_cleanse(out.data(), out.size());
    return s;
}

/* one request to the Puddle that made the link; its status, or -1 (not reached, or not proven) */
int call(puddle_join *j, const char *method, const char *target, const std::string &body, bool checked, std::string &out, std::string &why)
{
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    o.seal_pub = j->seal;
    o.peer_pub = checked ? j->sign : NULL;
    o.as_device = &j->key;
    o.direct = 1;
    o.extra_headers = j->header.c_str();
    o.max_body = 4u << 20;
    puddle_net_reply r;
    puddle_net_request(&j->addr, method, target, body.data(), body.size(), NULL, j->puddle, &o, &r);
    int status = -1;
    if (r.result == PUDDLE_NET_OK) {
        status = r.status;
        if (r.body)
            out.assign(r.body, r.body_len);
    } else {
        why = r.reason;
    }
    puddle_net_reply_free(&r);
    return status;
}

/* the signing key the Puddle's chain names, which must belong to the id in the link */
bool take_chain(puddle_join *j, const std::string &chain)
{
    puddle_chain_head h;
    char why[200];
    if (chain.empty() || puddle_chain_verify(chain.data(), chain.size(), j->puddle, &h, why, sizeof why) != 0)
        return false;
    memcpy(j->sign, h.sign_pub, 32);
    return true;
}

} // namespace

puddle_join *puddle_join_start(const char *link, const char *name, char check[7], char *err, size_t errlen)
{
    puddle_join *j = new puddle_join();
    std::string secret, reply, why;
    if (!link || !parse(link, j, secret)) {
        snprintf(err, errlen, "that isn't a pairing link. It starts puddle-pair:// and comes from a Puddle of yours");
        delete j;
        return NULL;
    }
    if (puddle_devkey_generate(&j->key) != 0) {
        snprintf(err, errlen, "cannot make a key");
        delete j;
        return NULL;
    }
    char hex[65], body[600];
    puddle_hex_encode(j->key.pub, 32, hex);
    puddle_jw w;
    puddle_jw_init(&w, body, sizeof body);
    puddle_jw_object(&w);
    puddle_jw_str(&w, "name", name);
    puddle_jw_str(&w, "key", hex);
    puddle_jw_str(&w, "secret", secret.c_str());
    puddle_jw_end_object(&w);
    size_t n = puddle_jw_finish(&w);
    int status = n ? call(j, "POST", "/device/v1/pair", std::string(body, n), false, reply, why) : -1;
    puddle_span p;
    if (status != 202 || puddle_json_member(reply.data(), reply.size(), "puddle", &p) != 0 ||
        !take_chain(j, str_member(std::string(p.p, p.len), "chain", 1u << 20))) {
        if (status == 404)
            snprintf(err, errlen, "that link has been used or has run out. Make a new one");
        else
            snprintf(err, errlen, "couldn't ask that Puddle (%s)", status < 0 ? why.c_str() : "it refused");
        delete j;
        return NULL;
    }
    puddle_device_check(j->key.pub, check);
    return j;
}

int puddle_join_poll(puddle_join *j, const char *data_dir, char *err, size_t errlen)
{
    std::string reply, why;
    int status = call(j, "GET", "/device/v1/status", "", true, reply, why);
    if (status < 0)
        return 0; /* not reached just now: ask again */
    /* another of the owner's devices may not have heard of this one for up to a minute, so one 404 says little */
    j->refused = status == 404 ? j->refused + 1 : 0;
    if (j->refused >= 40) {
        snprintf(err, errlen, "your other Puddle declined this device");
        return -1;
    }
    puddle_span v;
    if (status != 200 || puddle_json_member(reply.data(), reply.size(), "own", &v) != 0) {
        if (status == 200 && str_member(reply, "state", 16) == "active") {
            snprintf(err, errlen, "it was added there as a phone client, not as one of your Puddles. Remove it there and try again");
            return -1;
        }
        return 0;
    }
    if (call(j, "POST", "/device/v1/identity", "{}", true, reply, why) != 200) {
        snprintf(err, errlen, "it allowed this device, but the keys didn't arrive (%s). Make a new link and try again", why.c_str());
        return -1;
    }
    std::string keys = str_member(reply, "keys", PUDDLE_IDENTITY_KEYS_MAX), chain = str_member(reply, "chain", 1u << 20);
    int rc = puddle_identity_adopt(data_dir, keys.c_str(), chain.data(), chain.size(), err, errlen);
    OPENSSL_cleanse(&keys[0], keys.size());
    OPENSSL_cleanse(&reply[0], reply.size());
    return rc == 0 ? 1 : -1;
}

const char *puddle_join_address(const puddle_join *j)
{
    return j->where.c_str();
}

void puddle_join_free(puddle_join *j)
{
    if (!j)
        return;
    OPENSSL_cleanse(&j->key, sizeof j->key);
    delete j;
}
