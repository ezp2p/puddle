/* core/keyring.h: the history key, wrapped for each way in, in keyring.json. */
#include "core/keyring.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/history.h"
#include "base/json.h"
#include "base/log.h"
#include "platform/fsutil.h"
#include "platform/keychain.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mutex>
#include <string>
#include <vector>

namespace {

/* reading the keyring, changing it and writing it back is one step: a phone and the owner may both be at it */
std::recursive_mutex g_mu;

constexpr unsigned kDefaultLog2N = 17, kR = 8, kP = 1;

void seterr(char *err, size_t n, const char *fmt, ...)
{
    if (!err || !n)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

std::string hex(const unsigned char *b, size_t n)
{
    std::string s(2 * n + 1, '\0');
    puddle_hex_encode(b, (unsigned)n, &s[0]);
    s.resize(2 * n);
    return s;
}

bool unhex(const std::string &s, unsigned char *out, size_t n)
{
    return s.size() == 2 * n && puddle_hex_decode(s.c_str(), out, n) == 0;
}

/* The keyring as read: its kid, and each entry's JSON as it is, so a kind this version doesn't know is written back unchanged. */
struct Ring {
    std::string kid;
    std::vector<std::string> wraps;
};

std::string field(const std::string &entry, const char *key)
{
    puddle_span v;
    char buf[1024];
    if (puddle_json_member(entry.data(), entry.size(), key, &v) != 0 || puddle_json_string(v, buf, sizeof buf) != 0)
        return "";
    return buf;
}

int64_t number(const std::string &entry, const char *outer, const char *key)
{
    puddle_span o, v;
    int64_t n = -1;
    if (puddle_json_member(entry.data(), entry.size(), outer, &o) == 0 && puddle_json_member(o.p, o.len, key, &v) == 0)
        puddle_json_int64(v, &n);
    return n;
}

/* 0 read, 1 none, -1 damaged */
int load(puddle_storage *st, Ring &r, char *err, size_t errlen)
{
    char *text;
    size_t len;
    int rc = puddle_blob_get(st, PUDDLE_KEYRING_FILE, 1 << 20, &text, &len);
    if (rc == 1)
        return 1;
    if (rc != 0) {
        seterr(err, errlen, "cannot read %s: %s", PUDDLE_KEYRING_FILE, strerror(errno));
        return -1;
    }
    puddle_span v, wraps, item;
    char kid[PUDDLE_HISTORY_KID_LEN + 8];
    int64_t ver = 0;
    bool ok = puddle_json_valid_object(text, len) && puddle_json_member(text, len, "v", &v) == 0 && puddle_json_int64(v, &ver) == 0 &&
              ver == 1 && puddle_json_member(text, len, "kid", &v) == 0 && puddle_json_string(v, kid, sizeof kid) == 0 &&
              strlen(kid) == PUDDLE_HISTORY_KID_LEN && puddle_json_member(text, len, "wraps", &wraps) == 0;
    r.wraps.clear();
    size_t cur = 0;
    int got = 0;
    while (ok && (got = puddle_json_array_next(wraps, &cur, &item)) == 1)
        r.wraps.emplace_back(item.p, item.len);
    ok = ok && got == 0;
    if (ok)
        r.kid = kid;
    free(text);
    if (!ok) {
        seterr(err, errlen, "%s is damaged", PUDDLE_KEYRING_FILE);
        return -1;
    }
    return 0;
}

int save(puddle_storage *st, const Ring &r, char *err, size_t errlen)
{
    size_t cap = 256;
    for (const auto &w : r.wraps)
        cap += w.size() + 16;
    std::string buf(cap, '\0');
    puddle_jw w;
    puddle_jw_init(&w, &buf[0], buf.size());
    puddle_jw_object(&w);
    puddle_jw_num(&w, "v", 1);
    puddle_jw_str(&w, "kid", r.kid.c_str());
    puddle_jw_key(&w, "wraps");
    puddle_jw_array(&w);
    for (const auto &e : r.wraps)
        puddle_jw_raw(&w, e.data(), e.size());
    puddle_jw_end_array(&w);
    puddle_jw_end_object(&w);
    size_t n = puddle_jw_finish(&w);
    if (!n || puddle_blob_put(st, PUDDLE_KEYRING_FILE, buf.data(), n) != 0) {
        seterr(err, errlen, "cannot write %s: %s", PUDDLE_KEYRING_FILE, strerror(errno));
        return -1;
    }
    return 0;
}

int find(const Ring &r, const char *kind)
{
    for (size_t i = 0; i < r.wraps.size(); i++)
        if (field(r.wraps[i], "kind") == kind)
            return (int)i;
    return -1;
}

/* Replace the entry of its kind, or add it. */
void put_entry(Ring &r, const char *kind, const std::string &entry)
{
    int i = find(r, kind);
    if (i >= 0)
        r.wraps[(size_t)i] = entry;
    else
        r.wraps.push_back(entry);
}

/* an entry, written by hand: {"kind":..., then the pairs given} */
std::string entry_json(const char *kind, std::initializer_list<std::pair<const char *, std::string>> fields, const std::string &extra_raw = "")
{
    std::string buf(2048 + extra_raw.size(), '\0');
    puddle_jw w;
    puddle_jw_init(&w, &buf[0], buf.size());
    puddle_jw_object(&w);
    puddle_jw_str(&w, "kind", kind);
    for (const auto &[k, v] : fields)
        puddle_jw_str(&w, k, v.c_str());
    if (!extra_raw.empty()) {
        puddle_jw_key(&w, "scrypt");
        puddle_jw_raw(&w, extra_raw.data(), extra_raw.size());
    }
    puddle_jw_end_object(&w);
    buf.resize(puddle_jw_finish(&w));
    return buf;
}

/* open the wrapped key of `entry` under `kw` */
int unwrap(const Ring &r, const std::string &entry, const char *kind, const unsigned char kw[32], unsigned char hk[32])
{
    unsigned char wrapped[PUDDLE_WRAP_LEN];
    if (!unhex(field(entry, "wrapped"), wrapped, sizeof wrapped))
        return -1;
    return puddle_unwrap_history_key(kw, kind, r.kid.c_str(), wrapped, hk) == 0 ? 0 : -1;
}

/* the history key in hand must be this keyring's */
bool same_key(const Ring &r, const unsigned char hk[32])
{
    char kid[PUDDLE_HISTORY_KID_LEN + 1];
    return puddle_history_kid(hk, kid) == 0 && r.kid == kid;
}

int with_ring(puddle_storage *st, const unsigned char hk[32], Ring &r, char *err, size_t errlen)
{
    int rc = load(st, r, err, errlen);
    if (rc == 1)
        seterr(err, errlen, "there is no keyring here");
    if (rc != 0)
        return -1;
    if (!same_key(r, hk)) {
        seterr(err, errlen, "that history key isn't this keyring's");
        return -1;
    }
    return 0;
}

std::string wrapped_hex(const unsigned char kw[32], const char *kind, const unsigned char hk[32])
{
    unsigned char out[PUDDLE_WRAP_LEN];
    if (puddle_wrap_history_key(kw, kind, hk, NULL, out) != 0)
        return "";
    return hex(out, sizeof out);
}

} // namespace

int puddle_keyring_exists(puddle_storage *st)
{
    return puddle_blob_exists(st, PUDDLE_KEYRING_FILE) == 1;
}

static std::string identity_entry(const unsigned char enc_pub[32], const unsigned char hk[32])
{
    unsigned char enc[32], sealed[PUDDLE_HISTORY_KEY_LEN + 16];
    if (puddle_seal_history_key(enc_pub, hk, NULL, enc, sealed) != 0)
        return "";
    return entry_json("identity", { { "identity_key", hex(enc_pub, 32) }, { "enc", hex(enc, 32) }, { "sealed", hex(sealed, sizeof sealed) } });
}

int puddle_keyring_create(puddle_storage *st, const unsigned char enc_pub[32], unsigned char hk[32], char *err, size_t errlen)
{
    if (puddle_keyring_exists(st)) {
        seterr(err, errlen, "this data folder has a keyring already");
        return -1;
    }
    if (puddle_history_key_new(hk) != 0) {
        seterr(err, errlen, "cannot make a history key");
        return -1;
    }
    return puddle_keyring_create_with(st, enc_pub, hk, err, errlen);
}

int puddle_keyring_create_with(puddle_storage *st, const unsigned char enc_pub[32], const unsigned char hk[32], char *err,
                               size_t errlen)
{
    if (puddle_keyring_exists(st)) {
        seterr(err, errlen, "this data folder has a keyring already");
        return -1;
    }
    Ring r;
    char kid[PUDDLE_HISTORY_KID_LEN + 1];
    if (puddle_history_kid(hk, kid) != 0) {
        seterr(err, errlen, "cannot make a history key");
        return -1;
    }
    r.kid = kid;
    std::string e = identity_entry(enc_pub, hk);
    if (e.empty()) {
        seterr(err, errlen, "cannot seal the history key to the identity");
        return -1;
    }
    r.wraps.push_back(e);
    return save(st, r, err, errlen);
}

int puddle_keyring_has(puddle_storage *st, const char *kind)
{
    Ring r;
    return load(st, r, NULL, 0) == 0 && find(r, kind) >= 0;
}

int puddle_keyring_open_identity(puddle_storage *st, const unsigned char enc_sk[32], unsigned char hk[32], char *err, size_t errlen)
{
    Ring r;
    int rc = load(st, r, err, errlen);
    if (rc != 0)
        return rc;
    int i = find(r, "identity");
    if (i < 0)
        return 1;
    unsigned char enc[32], sealed[PUDDLE_HISTORY_KEY_LEN + 16];
    const std::string &e = r.wraps[(size_t)i];
    if (!unhex(field(e, "enc"), enc, 32) || !unhex(field(e, "sealed"), sealed, sizeof sealed) ||
        puddle_open_history_key(enc, enc_sk, r.kid.c_str(), sealed, hk) != 0) {
        seterr(err, errlen, "the identity's key doesn't open this keyring (an older recovery phrase?)");
        return -1;
    }
    return 0;
}

int puddle_keyring_open_keychain(puddle_storage *st, unsigned char hk[32], char *err, size_t errlen)
{
    Ring r;
    int rc = load(st, r, err, errlen);
    if (rc != 0)
        return rc;
    int i = find(r, "keychain");
    if (i < 0)
        return 1;
    const std::string &e = r.wraps[(size_t)i];
    unsigned char kw[32];
    rc = puddle_keychain_get(field(e, "name").c_str(), field(e, "stored").c_str(), kw);
    if (rc != 0) {
        if (rc < 0)
            seterr(err, errlen, "the system's keychain can't be asked now");
        return rc;
    }
    rc = unwrap(r, e, "keychain", kw, hk);
    OPENSSL_cleanse(kw, sizeof kw);
    if (rc != 0)
        seterr(err, errlen, "the key in the system's keychain doesn't open this keyring");
    return rc;
}

int puddle_keyring_open_passphrase(puddle_storage *st, const char *passphrase, unsigned char hk[32], char *err, size_t errlen)
{
    Ring r;
    int rc = load(st, r, err, errlen);
    if (rc != 0)
        return rc;
    int i = find(r, "passphrase");
    if (i < 0)
        return 1;
    const std::string &e = r.wraps[(size_t)i];
    unsigned char salt[PUDDLE_UNLOCK_SALT_LEN], kw[32];
    int64_t n = number(e, "scrypt", "log2_n"), rr = number(e, "scrypt", "r"), p = number(e, "scrypt", "p");
    if (!unhex(field(e, "salt"), salt, sizeof salt) || n < 0 || rr < 0 || p < 0 ||
        puddle_passphrase_key(passphrase, strlen(passphrase), salt, (unsigned)n, (unsigned)rr, (unsigned)p, kw) != 0) {
        seterr(err, errlen, "the keyring's passphrase entry is damaged");
        return -1;
    }
    rc = unwrap(r, e, "passphrase", kw, hk);
    OPENSSL_cleanse(kw, sizeof kw);
    if (rc != 0)
        seterr(err, errlen, "that isn't the passphrase");
    return rc;
}

int puddle_keyring_open_secret(puddle_storage *st, const void *secret, size_t len, unsigned char hk[32], char *err, size_t errlen)
{
    Ring r;
    int rc = load(st, r, err, errlen);
    if (rc != 0)
        return rc;
    int i = find(r, "secret");
    if (i < 0)
        return 1;
    const std::string &e = r.wraps[(size_t)i];
    unsigned char salt[PUDDLE_UNLOCK_SALT_LEN], kw[32];
    if (!unhex(field(e, "salt"), salt, sizeof salt) || puddle_secret_key(secret, len, salt, kw) != 0) {
        seterr(err, errlen, len < PUDDLE_SECRET_MIN ? "that secret is too short" : "the keyring's secret entry is damaged");
        return -1;
    }
    rc = unwrap(r, e, "secret", kw, hk);
    OPENSSL_cleanse(kw, sizeof kw);
    if (rc != 0)
        seterr(err, errlen, "that secret doesn't open this keyring");
    return rc;
}

int puddle_keyring_set_passphrase(puddle_storage *st, const unsigned char hk[32], const char *passphrase, unsigned log2_n, char *err,
                                  size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    if (strlen(passphrase) < PUDDLE_PASSPHRASE_MIN) {
        seterr(err, errlen, "a passphrase is at least %d characters", PUDDLE_PASSPHRASE_MIN);
        return -1;
    }
    Ring r;
    if (with_ring(st, hk, r, err, errlen) != 0)
        return -1;
    unsigned char salt[PUDDLE_UNLOCK_SALT_LEN], kw[32];
    unsigned cost = log2_n ? log2_n : kDefaultLog2N;
    if (RAND_bytes(salt, sizeof salt) != 1 || puddle_passphrase_key(passphrase, strlen(passphrase), salt, cost, kR, kP, kw) != 0) {
        seterr(err, errlen, "cannot make a key from the passphrase");
        return -1;
    }
    std::string w = wrapped_hex(kw, "passphrase", hk);
    OPENSSL_cleanse(kw, sizeof kw);
    if (w.empty()) {
        seterr(err, errlen, "cannot wrap the history key");
        return -1;
    }
    char cost_json[80];
    snprintf(cost_json, sizeof cost_json, "{\"log2_n\":%u,\"r\":%u,\"p\":%u}", cost, kR, kP);
    put_entry(r, "passphrase", entry_json("passphrase", { { "salt", hex(salt, sizeof salt) }, { "wrapped", w } }, cost_json));
    return save(st, r, err, errlen);
}

int puddle_keyring_set_secret(puddle_storage *st, const unsigned char hk[32], const void *secret, size_t len, char *err, size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    if (len < PUDDLE_SECRET_MIN) {
        seterr(err, errlen, "a container secret is at least %d bytes", PUDDLE_SECRET_MIN);
        return -1;
    }
    Ring r;
    if (with_ring(st, hk, r, err, errlen) != 0)
        return -1;
    unsigned char salt[PUDDLE_UNLOCK_SALT_LEN], kw[32];
    if (RAND_bytes(salt, sizeof salt) != 1 || puddle_secret_key(secret, len, salt, kw) != 0) {
        seterr(err, errlen, "cannot make a key from the secret");
        return -1;
    }
    std::string w = wrapped_hex(kw, "secret", hk);
    OPENSSL_cleanse(kw, sizeof kw);
    if (w.empty()) {
        seterr(err, errlen, "cannot wrap the history key");
        return -1;
    }
    put_entry(r, "secret", entry_json("secret", { { "salt", hex(salt, sizeof salt) }, { "wrapped", w } }));
    return save(st, r, err, errlen);
}

int puddle_keyring_set_keychain(puddle_storage *st, const unsigned char hk[32], char *err, size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    Ring r;
    if (with_ring(st, hk, r, err, errlen) != 0)
        return -1;
    if (!puddle_keychain_available()) {
        seterr(err, errlen, "there is no system keychain to keep it in");
        return -1;
    }
    unsigned char kw[32], tag[4];
    if (RAND_bytes(kw, sizeof kw) != 1 || RAND_bytes(tag, sizeof tag) != 1) {
        seterr(err, errlen, "cannot make a key");
        return -1;
    }
    std::string name = "puddle-" + r.kid.substr(0, 8) + "-" + hex(tag, sizeof tag), w = wrapped_hex(kw, "keychain", hk);
    char stored[1024];
    int ok = !w.empty() && puddle_keychain_put(name.c_str(), kw, stored, sizeof stored) == 0;
    OPENSSL_cleanse(kw, sizeof kw);
    if (!ok) {
        seterr(err, errlen, "the system's keychain wouldn't keep the key");
        return -1;
    }
    int old = find(r, "keychain");
    std::string old_name = old >= 0 ? field(r.wraps[(size_t)old], "name") : "", old_stored = old >= 0 ? field(r.wraps[(size_t)old], "stored") : "";
    if (stored[0])
        put_entry(r, "keychain", entry_json("keychain", { { "name", name }, { "stored", stored }, { "wrapped", w } }));
    else
        put_entry(r, "keychain", entry_json("keychain", { { "name", name }, { "wrapped", w } }));
    if (save(st, r, err, errlen) != 0) {
        puddle_keychain_remove(name.c_str(), stored);
        return -1;
    }
    if (!old_name.empty() && old_name != name)
        puddle_keychain_remove(old_name.c_str(), old_stored.c_str());
    return 0;
}

int puddle_keyring_reseal(puddle_storage *st, const unsigned char hk[32], const unsigned char enc_pub[32], char *err, size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    Ring r;
    if (with_ring(st, hk, r, err, errlen) != 0)
        return -1;
    std::string e = identity_entry(enc_pub, hk);
    if (e.empty()) {
        seterr(err, errlen, "cannot seal the history key to the identity");
        return -1;
    }
    put_entry(r, "identity", e);
    return save(st, r, err, errlen);
}

int puddle_keyring_remove(puddle_storage *st, const char *kind, char *err, size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    if (!strcmp(kind, "identity")) {
        seterr(err, errlen, "the identity's way in stays: it is how the recovery phrase gets history back");
        return -1;
    }
    if (!strcmp(kind, "device") || !strcmp(kind, "unlock")) {
        seterr(err, errlen, "phones are taken away one by one, in Settings");
        return -1;
    }
    Ring r;
    int rc = load(st, r, err, errlen);
    if (rc != 0)
        return rc;
    int i = find(r, kind);
    if (i < 0)
        return 1;
    std::string gone = r.wraps[(size_t)i];
    r.wraps.erase(r.wraps.begin() + i);
    if (save(st, r, err, errlen) != 0)
        return -1;
    if (!strcmp(kind, "keychain"))
        puddle_keychain_remove(field(gone, "name").c_str(), field(gone, "stored").c_str());
    return 0;
}

int puddle_keyring_kinds(puddle_storage *st, char *out, size_t cap)
{
    Ring r;
    if (!cap)
        return -1;
    out[0] = '\0';
    if (load(st, r, NULL, 0) != 0)
        return -1;
    std::string all;
    bool device = false;
    for (const auto &e : r.wraps) {
        std::string kind = field(e, "kind");
        if (kind == "unlock" || (kind == "device" && device)) /* not a way in; and phones are said once */
            continue;
        device = device || kind == "device";
        all += (all.empty() ? "" : ",") + kind;
    }
    snprintf(out, cap, "%s", all.c_str());
    return 0;
}

static int find_device(const Ring &r, const char *device)
{
    for (size_t i = 0; i < r.wraps.size(); i++)
        if (field(r.wraps[i], "kind") == "device" && field(r.wraps[i], "device") == device)
            return (int)i;
    return -1;
}

int puddle_keyring_set_device(puddle_storage *st, const unsigned char hk[32], const char *device, const unsigned char kw[32], char *err,
                              size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    Ring r;
    if (!pp_id_valid(device)) {
        seterr(err, errlen, "that isn't a device");
        return -1;
    }
    if (with_ring(st, hk, r, err, errlen) != 0)
        return -1;
    std::string w = wrapped_hex(kw, "device", hk);
    if (w.empty()) {
        seterr(err, errlen, "cannot wrap the history key");
        return -1;
    }
    std::string e = entry_json("device", { { "device", device }, { "wrapped", w } });
    int i = find_device(r, device);
    if (i >= 0)
        r.wraps[(size_t)i] = e;
    else
        r.wraps.push_back(e);
    return save(st, r, err, errlen);
}

int puddle_keyring_remove_device(puddle_storage *st, const char *device, char *err, size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    Ring r;
    int rc = load(st, r, err, errlen);
    if (rc != 0)
        return rc;
    int i = find_device(r, device);
    if (i < 0)
        return 1;
    r.wraps.erase(r.wraps.begin() + i);
    return save(st, r, err, errlen);
}

int puddle_keyring_has_device(puddle_storage *st, const char *device)
{
    Ring r;
    return load(st, r, NULL, 0) == 0 && find_device(r, device) >= 0;
}

int puddle_keyring_certify(puddle_storage *st, const unsigned char hk[32], const pp_signer *identity, char *err, size_t errlen)
{
    std::lock_guard<std::recursive_mutex> hold(g_mu);
    Ring r;
    if (with_ring(st, hk, r, err, errlen) != 0)
        return -1;
    unsigned char seed[32], pub[32];
    char cert[PP_UNLOCK_SIG_LEN + 1];
    int i = find(r, "unlock");
    bool had = i >= 0 && unhex(field(r.wraps[(size_t)i], "seed"), seed, 32);
    if ((!had && RAND_bytes(seed, 32) != 1) || pp_ed25519_public(seed, pub) != 0) {
        seterr(err, errlen, "cannot make an unlock key");
        return -1;
    }
    int rc = 0;
    if (!had || pp_unlock_cert_verify(identity->id, identity->pub, pub, field(r.wraps[(size_t)i], "cert").c_str()) != 1) {
        rc = pp_unlock_cert_sign(identity, pub, cert);
        if (rc != 0)
            seterr(err, errlen, "cannot certify the unlock key");
        else {
            put_entry(r, "unlock", entry_json("unlock", { { "seed", hex(seed, 32) }, { "cert", cert } }));
            rc = save(st, r, err, errlen);
        }
    }
    OPENSSL_cleanse(seed, sizeof seed);
    return rc;
}

int puddle_keyring_unlock_key(puddle_storage *st, unsigned char seed[32], char cert[PP_UNLOCK_SIG_LEN + 1],
                              char kid[PP_HISTORY_KID_LEN + 1])
{
    Ring r;
    int rc = load(st, r, NULL, 0);
    if (rc != 0)
        return rc;
    int i = find(r, "unlock");
    if (i < 0)
        return 1;
    std::string c = field(r.wraps[(size_t)i], "cert");
    if (!unhex(field(r.wraps[(size_t)i], "seed"), seed, 32) || c.size() != PP_UNLOCK_SIG_LEN)
        return -1;
    snprintf(cert, PP_UNLOCK_SIG_LEN + 1, "%s", c.c_str());
    snprintf(kid, PP_HISTORY_KID_LEN + 1, "%s", r.kid.c_str());
    return 0;
}

int puddle_keyring_open_key(puddle_storage *st, const char *kind, const unsigned char kw[32], unsigned char hk[32])
{
    Ring r;
    if (load(st, r, NULL, 0) != 0)
        return -1;
    if (!strcmp(kind, "history")) {
        if (!same_key(r, kw))
            return -1;
        memcpy(hk, kw, 32);
        return 0;
    }
    if (strcmp(kind, "device") != 0 && strcmp(kind, "passphrase") != 0)
        return -1;
    for (const auto &e : r.wraps)
        if (field(e, "kind") == kind && unwrap(r, e, kind, kw, hk) == 0)
            return 0;
    return -1;
}

int puddle_keyring_passphrase_key(puddle_storage *st, const char *passphrase, unsigned char kw[32])
{
    Ring r;
    int rc = load(st, r, NULL, 0);
    if (rc != 0)
        return rc;
    int i = find(r, "passphrase");
    if (i < 0)
        return 1;
    const std::string &e = r.wraps[(size_t)i];
    unsigned char salt[PUDDLE_UNLOCK_SALT_LEN];
    int64_t n = number(e, "scrypt", "log2_n"), rr = number(e, "scrypt", "r"), p = number(e, "scrypt", "p");
    return unhex(field(e, "salt"), salt, sizeof salt) && n >= 0 && rr >= 0 && p >= 0 &&
                   puddle_passphrase_key(passphrase, strlen(passphrase), salt, (unsigned)n, (unsigned)rr, (unsigned)p, kw) == 0
               ? 0
               : -1;
}

/* a small file's contents, trailing newlines left out */
static int read_secret_file(const char *path, std::string &out)
{
    int fd = puddle_fd_open(path, PUDDLE_F_READ);
    if (fd < 0)
        return -1;
    char buf[4096];
    int64_t n = puddle_fd_read(fd, buf, sizeof buf);
    puddle_fd_close(fd);
    if (n < 0 || n == (int64_t)sizeof buf)
        return -1;
    out.assign(buf, (size_t)n);
    OPENSSL_cleanse(buf, sizeof buf);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
        out.pop_back();
    return 0;
}

int puddle_keyring_unlock_quietly(puddle_storage *st, const char *secret_file, unsigned char hk[32], char *err, size_t errlen)
{
    if (secret_file && *secret_file && puddle_keyring_has(st, "secret")) {
        std::string secret;
        if (read_secret_file(secret_file, secret) != 0) {
            seterr(err, errlen, "cannot read the container secret in %s", secret_file);
            return -1;
        }
        int rc = puddle_keyring_open_secret(st, secret.data(), secret.size(), hk, err, errlen);
        OPENSSL_cleanse(&secret[0], secret.size());
        if (rc <= 0)
            return rc;
    }
    if (puddle_keychain_available() && puddle_keyring_has(st, "keychain")) {
        char why[200];
        int rc = puddle_keyring_open_keychain(st, hk, why, sizeof why);
        if (rc == 0)
            return 0;
        puddle_log(PUDDLE_LOG_WARN, "keyring: %s", rc < 0 ? why : "the system's keychain no longer has its key");
    }
    return 1;
}
