/* service/locked.h */
#include "service/locked.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "core/keyring.h"
#include "http/router.h"
#include "http/serve.h"
#include "http/tls.h"
#include "platform/net.h"
#include "platform/process.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

#define UNLOCK_PATH "/unlock/v1"

namespace {

constexpr int kMaxConnections = 16, kIoSeconds = 10;

struct Locked {
    puddle_storage *st = nullptr;
    SSL_CTX *tls = nullptr;
    std::string id, kid, offer; /* `offer`: GET's answer, the same for as long as it runs */
    unsigned char esk[32] = {}; /* this start's secret key, only here */
    unsigned char hk[32] = {};
    bool open = false;
    int active = 0;
    std::mutex mu;
};

bool for_us(const Locked *l, const puddle_request *req)
{
    static const char *const keys[] = { "id" };
    char v[1][PUDDLE_QUERY_VALUE_MAX];
    return !strcmp(req->path, UNLOCK_PATH) && puddle_query_parse(req->target, keys, 1, v) == 0 && l->id == v[0];
}

int nobody(void *, const char *) { return 0; }

size_t body_limit(void *user, const puddle_request *req, int)
{
    return !strcmp(req->method, "POST") && for_us((Locked *)user, req) ? 1024 : 0;
}

bool text(const char *b, size_t n, const char *key, char *out, size_t cap)
{
    puddle_span v;
    return puddle_json_member(b, n, key, &v) == 0 && puddle_json_string(v, out, cap) == 0;
}

bool bytes(const char *b, size_t n, const char *key, unsigned char *out, size_t len)
{
    char hex[200];
    return text(b, n, key, hex, sizeof hex) && strlen(hex) == 2 * len && puddle_hex_decode(hex, out, len) == 0;
}

bool try_open(Locked *l, const char *b, size_t n)
{
    char kind[32];
    unsigned char enc[32], ct[48], kw[32], hk[32];
    if (!puddle_json_valid_object(b, n) || !text(b, n, "kind", kind, sizeof kind) || !bytes(b, n, "enc", enc, 32) ||
        !bytes(b, n, "sealed", ct, 48) || pp_unlock_open(l->esk, l->kid.c_str(), kind, enc, ct, kw) != 0)
        return false;
    bool ok = puddle_keyring_open_key(l->st, kind, kw, hk) == 0;
    OPENSSL_cleanse(kw, sizeof kw);
    if (ok) {
        std::lock_guard<std::mutex> hold(l->mu);
        memcpy(l->hk, hk, 32);
        l->open = true;
    }
    OPENSSL_cleanse(hk, sizeof hk);
    return ok;
}

size_t route(void *user, const puddle_request *req, int, const unsigned char *body, size_t len, char *out, size_t cap, int *status)
{
    Locked *l = (Locked *)user;
    *status = 404;
    if (for_us(l, req)) {
        if (!strcmp(req->method, "GET")) {
            *status = 200;
            return puddle_http_response(200, "", l->offer.data(), l->offer.size(), out, cap);
        }
        if (!strcmp(req->method, "POST") && try_open(l, (const char *)body, len)) {
            *status = 204;
            return puddle_http_response(204, "", NULL, 0, out, cap);
        }
    }
    return puddle_http_error(404, out, cap);
}

int tls_read(void *io, void *buf, size_t cap)
{
    int n = SSL_read((SSL *)io, buf, (int)cap);
    return n > 0 ? n : SSL_get_error((SSL *)io, n) == SSL_ERROR_ZERO_RETURN ? 0 : -1;
}

int tls_write(void *io, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    while (len) {
        int w = SSL_write((SSL *)io, p, (int)len);
        if (w <= 0)
            return -1;
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

void connection(Locked *l, puddle_sock sock)
{
    SSL *ssl = SSL_new(l->tls);
    if (ssl && SSL_set_fd(ssl, puddle_sock_fd(sock)) == 1 && SSL_accept(ssl) == 1) {
        puddle_http_handler h = {};
        h.owner_check = nobody;
        h.body_limit = body_limit;
        h.route = route;
        h.user = l;
        h.deadline_seconds = kIoSeconds;
        puddle_io io = { tls_read, tls_write, ssl };
        puddle_http_serve(&h, &io, NULL);
        SSL_shutdown(ssl);
        puddle_sock_finish(sock);
    }
    SSL_free(ssl);
    puddle_sock_close(sock);
    std::lock_guard<std::mutex> hold(l->mu);
    l->active--;
}

/* what GET answers: who this is, and the key to seal to, proven */
bool make_offer(Locked *l, char *err, size_t errlen)
{
    unsigned char seed[32], pub[32], epk[32];
    char cert[PP_UNLOCK_SIG_LEN + 1], kid[PP_HISTORY_KID_LEN + 1], sig[PP_UNLOCK_SIG_LEN + 1], why[200], hex[65];
    if (puddle_keyring_unlock_key(l->st, seed, cert, kid) != 0) {
        snprintf(err, errlen, "this Puddle can't be unlocked from a phone or with `puddled --unlock` until it has been started, unlocked, once");
        return false;
    }
    char *chain;
    size_t cl;
    puddle_chain_head head;
    if (puddle_blob_get(l->st, "identity/chain.jsonl", 0, &chain, &cl) != 0) {
        snprintf(err, errlen, "the identity's key chain can't be read");
        return false;
    }
    bool ok = puddle_chain_verify(chain, cl, NULL, &head, why, sizeof why) == 0 && RAND_bytes(l->esk, 32) == 1 &&
              pp_x25519_public(l->esk, epk) == 0 && pp_ed25519_public(seed, pub) == 0 &&
              pp_unlock_offer_sign(seed, head.id, kid, epk, sig) == 0;
    OPENSSL_cleanse(seed, sizeof seed);
    if (ok) {
        l->id = head.id;
        l->kid = kid;
        std::string buf(cl * 2 + 2048, '\0');
        puddle_jw w;
        puddle_jw_init(&w, &buf[0], buf.size());
        puddle_jw_object(&w);
        puddle_jw_num(&w, "v", 1);
        puddle_jw_str(&w, "kid", kid);
        puddle_hex_encode(epk, 32, hex);
        puddle_jw_str(&w, "key", hex);
        puddle_jw_str(&w, "sig", sig);
        puddle_hex_encode(pub, 32, hex);
        puddle_jw_str(&w, "unlock_key", hex);
        puddle_jw_str(&w, "cert", cert);
        puddle_jw_key(&w, "chain");
        puddle_jw_string_n(&w, chain, cl);
        puddle_jw_end_object(&w);
        size_t n = puddle_jw_finish(&w);
        ok = n > 0;
        buf.resize(n);
        l->offer = buf;
    }
    free(chain);
    if (!ok)
        snprintf(err, errlen, "cannot make a key to be unlocked with");
    return ok;
}

} // namespace

int puddle_locked_serve(const puddle_config *cfg, int (*stopped)(void), unsigned char hk[32], char *err, size_t errlen)
{
    puddle_ignore_broken_pipe();
    Locked l;
    puddle_sock listener = PUDDLE_SOCK_NONE;
    int rc = -1;
    l.st = puddle_storage_open_files(cfg->data_dir, err, errlen);
    if (l.st && make_offer(&l, err, errlen) && (l.tls = puddle_tls_context(cfg->dir, err, errlen)) != nullptr &&
        puddle_sock_listen(cfg->address, cfg->port, &listener, err, errlen) == 0) {
        for (rc = 1; !stopped();) {
            {
                std::lock_guard<std::mutex> hold(l.mu);
                if (l.open) {
                    rc = 0;
                    break;
                }
            }
            int ready;
            if (puddle_sock_poll(&listener, 1, 200, &ready) <= 0)
                continue;
            char peer[64];
            int out_of_fds = 0;
            puddle_sock s = puddle_sock_accept(listener, kIoSeconds, peer, sizeof peer, &out_of_fds);
            if (s == PUDDLE_SOCK_NONE) {
                if (out_of_fds)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            bool busy;
            {
                std::lock_guard<std::mutex> hold(l.mu);
                busy = l.active >= kMaxConnections;
                if (!busy)
                    l.active++;
            }
            if (busy) {
                puddle_sock_close(s);
                continue;
            }
            try {
                std::thread(connection, &l, s).detach();
            } catch (const std::system_error &) {
                puddle_sock_close(s);
                std::lock_guard<std::mutex> hold(l.mu);
                l.active--;
            }
        }
        puddle_sock_close(listener);
        listener = PUDDLE_SOCK_NONE;
        for (;;) { /* each ends within its deadline */
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::lock_guard<std::mutex> hold(l.mu);
            if (l.active == 0)
                break;
        }
        if (rc == 0) {
            memcpy(hk, l.hk, 32);
            puddle_storage_remember_history_key(cfg->data_dir, hk);
        }
    }
    OPENSSL_cleanse(l.esk, sizeof l.esk);
    OPENSSL_cleanse(l.hk, sizeof l.hk);
    SSL_CTX_free(l.tls);
    puddle_storage_close(l.st);
    return rc;
}

int puddle_unlock_offer_read(const char *b, size_t n, const char *id, puddle_unlock_offer *o)
{
    char sig[128], cert[128], kid[64], why[200];
    unsigned char pub[32];
    puddle_span v;
    if (!puddle_json_valid_object(b, n) || !text(b, n, "kid", kid, sizeof kid) || strlen(kid) != PP_HISTORY_KID_LEN ||
        !bytes(b, n, "key", o->key, 32) || !text(b, n, "sig", sig, sizeof sig) || !bytes(b, n, "unlock_key", pub, 32) ||
        !text(b, n, "cert", cert, sizeof cert) || puddle_json_member(b, n, "chain", &v) != 0)
        return -1;
    std::string chain(v.len + 1, '\0');
    if (puddle_json_string(v, &chain[0], chain.size()) != 0 ||
        puddle_chain_verify(chain.c_str(), strlen(chain.c_str()), id, &o->head, why, sizeof why) != 0 ||
        pp_unlock_cert_verify(id, o->head.sign_pub, pub, cert) != 1 || pp_unlock_offer_verify(pub, id, kid, o->key, sig) != 1)
        return -1;
    memcpy(o->kid, kid, sizeof o->kid);
    return 0;
}

size_t puddle_unlock_body(const puddle_unlock_offer *o, const char *kind, const unsigned char kw[32], char *out, size_t cap)
{
    unsigned char enc[32], ct[48];
    char eh[65], ch[97];
    if (pp_unlock_seal(o->key, o->kid, kind, kw, NULL, enc, ct) != 0)
        return 0;
    puddle_hex_encode(enc, 32, eh);
    puddle_hex_encode(ct, 48, ch);
    puddle_jw w;
    puddle_jw_init(&w, out, cap);
    puddle_jw_object(&w);
    puddle_jw_str(&w, "kind", kind);
    puddle_jw_str(&w, "enc", eh);
    puddle_jw_str(&w, "sealed", ch);
    puddle_jw_end_object(&w);
    return puddle_jw_finish(&w);
}
