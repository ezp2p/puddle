#include "core/devices.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "core/account.h"
#include "core/identity.h"
#include "platform/fsutil.h"

#include <array>
#include <errno.h>
#include <vector>
#include <mutex>
#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

static void seterr(char *err, size_t n, const char *fmt, ...)
{
    if (!err || !n)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

/* ---- keys ---- */

int puddle_devkey_from_seed(puddle_devkey *k, const unsigned char seed[32])
{
    memset(k, 0, sizeof *k);
    EVP_PKEY *pk = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32);
    size_t pl = 32;
    int ok = pk && EVP_PKEY_get_raw_public_key(pk, k->pub, &pl) == 1 && pl == 32;
    EVP_PKEY_free(pk);
    if (!ok)
        return -1;
    memcpy(k->priv, seed, 32);
    puddle_device_id(k->pub, k->id);
    return 0;
}

int puddle_devkey_generate(puddle_devkey *k)
{
    unsigned char seed[32];
    if (RAND_bytes(seed, sizeof seed) != 1)
        return -1;
    int rc = puddle_devkey_from_seed(k, seed);
    OPENSSL_cleanse(seed, sizeof seed);
    return rc;
}

int puddle_devkey_sign(void *user, const void *data, size_t len, unsigned char sig[64])
{
    const puddle_devkey *k = (const puddle_devkey *)user;
    EVP_PKEY *pk = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, k->priv, 32);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    size_t sl = 64;
    int ok = pk && ctx && EVP_DigestSignInit(ctx, NULL, NULL, NULL, pk) == 1 && EVP_DigestSign(ctx, sig, &sl, (const unsigned char *)data, len) == 1 && sl == 64;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pk);
    return ok ? 0 : -1;
}

static void device_hash(const unsigned char pub[32], unsigned char out[32])
{
    static const char label[] = "puddle-device-v1\n";
    unsigned char buf[sizeof label - 1 + 32];
    memcpy(buf, label, sizeof label - 1);
    memcpy(buf + sizeof label - 1, pub, 32);
    SHA256(buf, sizeof buf, out);
}

void puddle_device_id(const unsigned char pub[32], char out[PUDDLE_DEVICE_ID_LEN + 1])
{
    unsigned char h[32];
    device_hash(pub, h);
    puddle_base32_encode(h, 32, out, PUDDLE_DEVICE_ID_LEN + 1);
}

void puddle_device_check(const unsigned char pub[32], char out[7])
{
    unsigned char h[32];
    device_hash(pub, h);
    uint32_t v = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
    snprintf(out, 7, "%06u", (unsigned)(v % 1000000u));
}

/* ---- the list ---- */


struct puddle_devices {
    std::mutex mu;
    puddle_storage *storage;
    puddle_storage *owned; /* the files driver opened for a data directory; NULL when handed one */
    puddle_account *account;
    bool damaged;
    puddle_device items[PUDDLE_DEVICES_MAX];
    size_t n;
    char secret[PUDDLE_PAIR_SECRET_LEN + 1]; /* "" when none */
    int64_t secret_until;
};

static const char *state_name(puddle_device_state s) { return s == PUDDLE_DEVICE_ACTIVE ? "active" : "pending"; }

/* Kept in the account log (core/account.h), kind "device", keyed by the device id: {"name","key","state","created"}. */
#define KIND "device"

static int encode_one(const puddle_device *x, char *buf, size_t cap)
{
    char hex[65];
    puddle_hex_encode(x->pub, 32, hex);
    puddle_jw w;
    puddle_jw_init(&w, buf, cap);
    puddle_jw_object(&w);
    puddle_jw_str(&w, "name", x->name);
    puddle_jw_str(&w, "key", hex);
    puddle_jw_str(&w, "state", state_name(x->state));
    puddle_jw_num(&w, "created", x->created_ms);
    if (x->may_unlock)
        puddle_jw_flag(&w, "unlock", 1);
    if (x->own)
        puddle_jw_flag(&w, "own", 1);
    puddle_jw_end_object(&w);
    return puddle_jw_finish(&w) ? 0 : -1;
}

/* caller holds the lock */
static int save(puddle_devices *d, char *err, size_t errlen)
{
    std::vector<std::array<char, 512>> bufs(d->n);
    const char *keys[PUDDLE_DEVICES_MAX], *vals[PUDDLE_DEVICES_MAX];
    for (size_t i = 0; i < d->n; i++) {
        if (encode_one(&d->items[i], bufs[i].data(), bufs[i].size()) != 0) {
            seterr(err, errlen, "cannot save the device list: a name too long");
            return -1;
        }
        keys[i] = d->items[i].id;
        vals[i] = bufs[i].data();
    }
    int rc = puddle_account_sync(d->account, KIND, d->n, keys, vals);
    if (rc != 0)
        seterr(err, errlen, "cannot save the device list: %s", strerror(errno));
    return rc;
}

static int load_one(void *user, const char *id, const char *json, size_t len)
{
    puddle_devices *d = (puddle_devices *)user;
    if (d->n == PUDDLE_DEVICES_MAX) { /* more than are ever kept: not left out, or saving would drop them */
        d->damaged = true;
        return 1;
    }
    puddle_device *x = &d->items[d->n];
    memset(x, 0, sizeof *x);
    char hex[80], st[16];
    puddle_span v;
    if (puddle_json_member(json, len, "name", &v) != 0 || puddle_json_string(v, x->name, sizeof x->name) != 0 ||
        puddle_json_member(json, len, "key", &v) != 0 || puddle_json_string(v, hex, sizeof hex) != 0 || strlen(hex) != 64 ||
        puddle_hex_decode(hex, x->pub, 32) != 0 || puddle_json_member(json, len, "state", &v) != 0 ||
        puddle_json_string(v, st, sizeof st) != 0 || puddle_json_member(json, len, "created", &v) != 0 ||
        puddle_json_int64(v, &x->created_ms) != 0 || (strcmp(st, "active") != 0 && strcmp(st, "pending") != 0)) {
        d->damaged = true;
        return 1;
    }
    x->may_unlock = puddle_json_member(json, len, "unlock", &v) == 0 && v.len == 4 && !memcmp(v.p, "true", 4);
    x->own = puddle_json_member(json, len, "own", &v) == 0 && v.len == 4 && !memcmp(v.p, "true", 4);
    x->state = !strcmp(st, "active") ? PUDDLE_DEVICE_ACTIVE : PUDDLE_DEVICE_PENDING;
    puddle_device_id(x->pub, x->id);
    if (strcmp(x->id, id) != 0) {
        d->damaged = true;
        return 1;
    }
    d->n++;
    return 0;
}

static int load(puddle_devices *d, char *err, size_t errlen)
{
    d->account = puddle_account_of(d->storage);
    if (!d->account || puddle_account_each(d->account, KIND, load_one, d) != 0) {
        seterr(err, errlen, "cannot read the device list");
        return -1;
    }
    if (d->damaged) { /* not quietly emptied: saving what was read would drop the rest */
        seterr(err, errlen, "the device list is damaged");
        return -1;
    }
    return 0;
}

int puddle_devices_reload(puddle_devices *d)
{
    std::lock_guard<std::mutex> hold(d->mu);
    char err[200];
    d->n = 0;
    d->damaged = false;
    return load(d, err, sizeof err);
}

puddle_devices *puddle_devices_open(const char *data_dir, char *err, size_t errlen)
{
    puddle_storage *st = puddle_storage_open_files(data_dir, err, errlen);
    if (!st)
        return NULL;
    puddle_devices *d = puddle_devices_open_with(st, err, errlen);
    if (!d)
        puddle_storage_close(st);
    else
        d->owned = st;
    return d;
}

puddle_devices *puddle_devices_open_with(puddle_storage *st, char *err, size_t errlen)
{
    puddle_devices *d = new (std::nothrow) puddle_devices();
    if (!d) {
        seterr(err, errlen, "out of memory");
        return NULL;
    }
    d->storage = st;
    d->owned = NULL;
    if (load(d, err, errlen) != 0) {
        puddle_devices_close(d);
        return NULL;
    }
    return d;
}

void puddle_devices_close(puddle_devices *d)
{
    if (!d)
        return;
    OPENSSL_cleanse(d->secret, sizeof d->secret);
    puddle_storage_close(d->owned);
    delete d;
}

int puddle_devices_new_secret(puddle_devices *d, int64_t now_ms, char out[PUDDLE_PAIR_SECRET_LEN + 1], int64_t *expires_ms)
{
    unsigned char raw[PUDDLE_PAIR_SECRET_LEN / 2];
    if (RAND_bytes(raw, sizeof raw) != 1)
        return -1;
    d->mu.lock();
    puddle_hex_encode(raw, sizeof raw, d->secret);
    d->secret_until = now_ms + PUDDLE_PAIR_MS;
    memcpy(out, d->secret, PUDDLE_PAIR_SECRET_LEN + 1);
    if (expires_ms)
        *expires_ms = d->secret_until;
    d->mu.unlock();
    OPENSSL_cleanse(raw, sizeof raw);
    return 0;
}

/* caller holds the lock */
static int secret_ok_locked(const puddle_devices *d, const char *secret, int64_t now_ms)
{
    if (!secret || strlen(secret) != PUDDLE_PAIR_SECRET_LEN || !d->secret[0] || now_ms >= d->secret_until)
        return 0;
    return CRYPTO_memcmp(secret, d->secret, PUDDLE_PAIR_SECRET_LEN) == 0;
}

int puddle_devices_secret_ok(puddle_devices *d, const char *secret, int64_t now_ms)
{
    d->mu.lock();
    int ok = secret_ok_locked(d, secret, now_ms);
    d->mu.unlock();
    return ok;
}

static puddle_device *find(puddle_devices *d, const char *id)
{
    for (size_t i = 0; id && i < d->n; i++)
        if (!strcmp(d->items[i].id, id))
            return &d->items[i];
    return NULL;
}

int puddle_devices_pair(puddle_devices *d, const char *secret, const unsigned char pub[32], const char *name, int64_t now_ms,
                        puddle_device *out, char *err, size_t errlen)
{
    char id[PUDDLE_DEVICE_ID_LEN + 1];
    puddle_device_id(pub, id);
    d->mu.lock();
    int rc;
    puddle_device *had = find(d, id);
    if (!secret_ok_locked(d, secret, now_ms)) {
        rc = 1;
    } else if (had) {
        if (out)
            *out = *had;
        rc = 2;
    } else if (d->n == PUDDLE_DEVICES_MAX) {
        seterr(err, errlen, "there are %d devices already", PUDDLE_DEVICES_MAX);
        rc = 3;
    } else {
        puddle_device *x = &d->items[d->n++];
        memset(x, 0, sizeof *x);
        memcpy(x->id, id, sizeof x->id);
        snprintf(x->name, sizeof x->name, "%s", name);
        memcpy(x->pub, pub, 32);
        x->state = PUDDLE_DEVICE_PENDING;
        x->created_ms = now_ms;
        if (save(d, err, errlen) != 0) {
            d->n--;
            rc = -1;
        } else {
            OPENSSL_cleanse(d->secret, sizeof d->secret); /* one use */
            d->secret_until = 0;
            if (out)
                *out = *x;
            rc = 0;
        }
    }
    d->mu.unlock();
    return rc;
}

int puddle_devices_get(puddle_devices *d, const char *id, puddle_device *out)
{
    d->mu.lock();
    puddle_device *x = find(d, id);
    if (x && out)
        *out = *x;
    d->mu.unlock();
    return x ? 0 : 1;
}

static int newest_first(const void *a, const void *b)
{
    int64_t x = ((const puddle_device *)a)->created_ms, y = ((const puddle_device *)b)->created_ms;
    return x < y ? 1 : x > y ? -1 : 0;
}

int puddle_devices_list(puddle_devices *d, puddle_device **out, size_t *count)
{
    d->mu.lock();
    size_t n = d->n;
    puddle_device *copy = (puddle_device *)malloc((n ? n : 1) * sizeof *copy);
    if (copy && n)
        memcpy(copy, d->items, n * sizeof *copy);
    d->mu.unlock();
    if (!copy)
        return -1;
    qsort(copy, n, sizeof *copy, newest_first);
    *out = copy;
    *count = n;
    return 0;
}

static int accept(puddle_devices *d, const char *id, int own, char *err, size_t errlen)
{
    d->mu.lock();
    puddle_device *x = find(d, id);
    int rc = 0;
    if (!x) {
        rc = 1;
    } else if (x->state != PUDDLE_DEVICE_PENDING) {
        rc = 2;
    } else {
        x->state = PUDDLE_DEVICE_ACTIVE;
        x->own = own;
        if (save(d, err, errlen) != 0) {
            x->state = PUDDLE_DEVICE_PENDING;
            x->own = 0;
            rc = -1;
        }
    }
    d->mu.unlock();
    return rc;
}

int puddle_devices_accept(puddle_devices *d, const char *id, char *err, size_t errlen)
{
    return accept(d, id, 0, err, errlen);
}

int puddle_devices_accept_own(puddle_devices *d, const char *id, char *err, size_t errlen)
{
    return accept(d, id, 1, err, errlen);
}

int puddle_devices_remove(puddle_devices *d, const char *id, int only_pending, char *err, size_t errlen)
{
    d->mu.lock();
    puddle_device *x = find(d, id);
    int rc = 0;
    if (!x) {
        rc = 1;
    } else if (only_pending && x->state != PUDDLE_DEVICE_PENDING) {
        rc = 2;
    } else {
        size_t i = (size_t)(x - d->items);
        puddle_device gone = *x;
        memmove(&d->items[i], &d->items[i + 1], (d->n - i - 1) * sizeof *x);
        d->n--;
        if (save(d, err, errlen) != 0) { /* put it back: the file still says it is there */
            memmove(&d->items[i + 1], &d->items[i], (d->n - i) * sizeof *x);
            d->items[i] = gone;
            d->n++;
            rc = -1;
        }
    }
    d->mu.unlock();
    return rc;
}

int puddle_devices_allow_unlock(puddle_devices *d, const char *id, int allow, char *err, size_t errlen)
{
    std::lock_guard<std::mutex> hold(d->mu);
    puddle_device *x = find(d, id);
    if (!x)
        return 1;
    if (x->state != PUDDLE_DEVICE_ACTIVE)
        return 2;
    int was = x->may_unlock;
    x->may_unlock = allow ? 1 : 0;
    if (save(d, err, errlen) != 0) {
        x->may_unlock = was;
        return -1;
    }
    return 0;
}

void puddle_devices_seen(puddle_devices *d, const char *id, int64_t now_ms)
{
    d->mu.lock();
    puddle_device *x = find(d, id);
    if (x)
        x->last_seen_ms = now_ms;
    d->mu.unlock();
}

static int key_of(puddle_devices *d, const char *id, const char *kid, unsigned char pub[32], int pending_too)
{
    if (!d || !id || !kid)
        return 0;
    d->mu.lock();
    puddle_device *x = find(d, id);
    int ok = 0;
    if (x && (pending_too || (x->state == PUDDLE_DEVICE_ACTIVE && !x->own))) {
        char k[65];
        puddle_key_id(x->pub, k);
        if (!strcmp(k, kid)) {
            memcpy(pub, x->pub, 32);
            ok = 1;
        }
    }
    d->mu.unlock();
    return ok;
}

int puddle_devices_key(void *devices, const char *id, const char *kid, unsigned char sign_pub[32])
{
    return key_of((puddle_devices *)devices, id, kid, sign_pub, 0);
}

int puddle_devices_key_any(void *devices, const char *id, const char *kid, unsigned char sign_pub[32])
{
    return key_of((puddle_devices *)devices, id, kid, sign_pub, 1);
}

int puddle_devices_is_active(puddle_devices *d, const char *id)
{
    if (!d)
        return 0;
    d->mu.lock();
    puddle_device *x = find(d, id);
    int ok = x && x->state == PUDDLE_DEVICE_ACTIVE && !x->own;
    d->mu.unlock();
    return ok;
}
