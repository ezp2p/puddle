#include "federation/own.h"
#include "federation/pools.h"
#include "service/levee.h"
#include "service/levee_copy.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "base/seal.h"
#include "core/devices.h"
#include "core/identity.h"
#include "core/levee.h"
#include "core/streams.h"
#include "federation/files.h"
#include "federation/keysync.h"
#include "storage/files.h"
#include "http/client.h"
#include "http/http.h"
#include "platform/fsutil.h"

#include <array>
#include <atomic>
#include <deque>
#include <vector>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
#include <thread>

namespace {

struct Worker {
    puddle_ctx *ctx = nullptr;
    const puddle_router *router = nullptr;
    std::thread thread;
    std::mutex mu;
    std::condition_variable cv;
    bool stop = false, kick = false;
    std::atomic<bool> attached{ false };
    puddle_sock sock = PUDDLE_SOCK_NONE; /* the request waiting on the Levee now, cut to stop */
    std::string peers_sent;              /* what the Levee was last told */
    struct FileJob {
        std::string file;
        std::array<unsigned char, 32> key;
        std::vector<std::string> for_whom;
    };
    std::deque<FileJob> files; /* to leave at the Levee (spec/06, "Files") */
    uint64_t moved_seen = 0;   /* the note of another device's move last heard from this Levee */
    int64_t moved_tried = 0;   /* when we last tried to follow it */
};

constexpr size_t INBOX_MAX = 16u << 20;
constexpr size_t RESPONSE_MAX = 4u << 20;

void on_socket(void *user, puddle_sock s)
{
    Worker *w = (Worker *)user;
    std::lock_guard<std::mutex> g(w->mu);
    w->sock = s;
}

/* One request of ours to our Levee: signed for it in X-Levee-Signature, sealed to it when `sealed`, never through itself. */
void levee_call(Worker *w, const puddle_levee_state &lv, const char *method, const std::string &target, const std::string &body, bool sealed,
                const std::string &extra, const char *content_type, int total_s, size_t max_body, puddle_net_reply *r)
{
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    o.direct = 1;
    o.sig_header = "X-Levee-Signature";
    o.extra_headers = extra.c_str();
    o.content_type = content_type;
    o.total_timeout_s = total_s;
    o.io_timeout_s = total_s;
    o.connect_timeout_s = 10;
    o.max_body = max_body;
    o.seal_pub = sealed ? lv.seal_key : nullptr;
    if (w) {
        o.on_socket = on_socket;
        o.user = w;
    }
    puddle_net_request(&lv.address, method, target.c_str(), body.empty() ? nullptr : body.data(), body.size(), w ? w->ctx->identity : nullptr,
                       lv.id, &o, r);
}

/* which of the owner's devices is asking, and whether it keeps everything: a Levee with several attached chooses by it */
std::string device_headers(const puddle_ctx *ctx)
{
    if (!ctx || !ctx->device_id[0])
        return "";
    /* the only device a person has keeps everything, whatever `history:` says */
    int history = puddle_own_others(ctx) ? ctx->config->history_days : 0;
    return std::string("X-Puddle-Device: ") + ctx->device_id + "\r\nX-Puddle-History: " + std::to_string(history) + "\r\n";
}

std::string json_str(const char *json, size_t len, const char *key)
{
    puddle_span v;
    static thread_local char buf[1 << 16];
    if (puddle_json_member(json, len, key, &v) != 0 || puddle_json_string(v, buf, sizeof buf) != 0)
        return "";
    return buf;
}

/* Attach: with the join link's token the first time, without it after. Fills `st` from the answer. 0, or -1 with `err`. */
int attach(puddle_ctx *ctx, Worker *w, const puddle_address &addr, const char *levee_id, const unsigned char seal_key[32], const char *token,
           puddle_levee_state *st, char *err, size_t errlen)
{
    size_t cl = 0;
    char *chain = puddle_identity_chain(ctx->identity, &cl);
    if (!chain) {
        snprintf(err, errlen, "cannot read our key chain");
        return -1;
    }
    std::string body(16 + cl * 2 + 64, '\0');
    puddle_jw jw;
    puddle_jw_init(&jw, body.data(), body.size());
    puddle_jw_object(&jw);
    puddle_jw_key(&jw, "chain");
    puddle_jw_string_n(&jw, chain, cl);
    if (token && *token)
        puddle_jw_str(&jw, "token", token);
    puddle_jw_end_object(&jw);
    size_t bl = puddle_jw_finish(&jw);
    free(chain);
    body.resize(bl);

    puddle_levee_state tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.address = addr;
    snprintf(tmp.id, sizeof tmp.id, "%s", levee_id);
    memcpy(tmp.seal_key, seal_key, 32);
    puddle_net_reply r;
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    (void)o;
    if (w) {
        levee_call(w, tmp, "POST", "/levee/v1/attach", body, true, device_headers(ctx), nullptr, 20, 0, &r);
    } else {
        Worker none;
        none.ctx = ctx;
        levee_call(&none, tmp, "POST", "/levee/v1/attach", body, true, device_headers(ctx), nullptr, 20, 0, &r);
    }
    int rc = -1;
    if (r.result != PUDDLE_NET_OK) {
        snprintf(err, errlen, "%s", r.reason[0] ? r.reason : "cannot reach the Levee");
    } else if (r.status == 404) {
        snprintf(err, errlen, "the Levee didn't take us: the link was used already, or another Puddle is joined there");
    } else if (r.status != 200 || !r.opened || !r.body) {
        snprintf(err, errlen, "the Levee answered oddly (HTTP %d)", r.status);
    } else {
        const char *j = r.body;
        size_t n = r.body_len;
        puddle_span lvv, tv, v;
        unsigned char key[40];
        size_t kl = 0;
        char want[PP_ID_LEN + 1];
        if (!puddle_json_valid_object(j, n) || puddle_json_member(j, n, "levee", &lvv) != 0 ||
            json_str(lvv.p, lvv.len, "id") != levee_id || puddle_base64_decode(json_str(lvv.p, lvv.len, "key").c_str(), key, sizeof key, &kl) != 0 ||
            kl != 32) {
            snprintf(err, errlen, "the Levee's answer is malformed");
        } else {
            pp_key_id_b32(PP_LABEL_LEVEE, key, want);
            if (strcmp(want, levee_id) != 0) {
                snprintf(err, errlen, "the Levee's key isn't the one its link names");
            } else {
                *st = tmp;
                st->joined = 1;
                memcpy(st->key, key, 32);
                puddle_address there;
                std::string a = json_str(j, n, "address");
                if (!a.empty() && puddle_address_parse(a.c_str(), &there) == 0)
                    st->address = there; /* where others reach it: what it says, which may differ from how the link spelled it */
                if (puddle_json_member(j, n, "turn", &tv) == 0) {
                    int64_t port = 0;
                    if (puddle_json_member(tv.p, tv.len, "port", &v) == 0 && puddle_json_int64(v, &port) == 0 && port > 0 && port < 65536)
                        st->turn_port = (unsigned)port;
                    snprintf(st->turn_user, sizeof st->turn_user, "%s", json_str(tv.p, tv.len, "username").c_str());
                    snprintf(st->turn_pass, sizeof st->turn_pass, "%s", json_str(tv.p, tv.len, "password").c_str());
                }
                rc = 0;
            }
        }
    }
    puddle_net_reply_free(&r);
    return rc;
}

/* ---- one relay for all the owner's devices (spec/06, "Changing the relay") ---- */

/* What a device leaves at the Levee it moved from, for the others still there: where to go. Sealed as the copy of the history
 * is, so only they can read or write it. */
std::string moved_note(puddle_ctx *ctx, const puddle_levee_state &to)
{
    unsigned char key[PP_HISTORY_KEY_LEN];
    if (puddle_identity_copy_key(ctx->identity, key) != 0)
        return "";
    char seal[65];
    puddle_hex_encode(to.seal_key, 32, seal);
    const std::string plain = std::string("{\"moved\":1,\"address\":\"") + to.address.address + "\",\"id\":\"" + to.id + "\",\"seal\":\"" +
                              seal + "\"}";
    const std::string sealed = puddle_copy_seal(key, plain);
    std::string out(sealed.size() * 4 / 3 + 8, '\0');
    out.resize(puddle_base64_encode((const unsigned char *)sealed.data(), sealed.size(), out.data(), out.size()));
    return out;
}

/* Tell `at` where its other devices are to go ("" = here). Whether it is settled: told, or nothing there to tell. */
bool tell_moved(puddle_ctx *ctx, Worker *w, const puddle_levee_state &at, const std::string &note)
{
    Worker none;
    none.ctx = ctx;
    puddle_net_reply r;
    levee_call(w ? w : &none, at, "POST", "/levee/v1/moved", "{\"note\":\"" + note + "\"}", false, device_headers(ctx), nullptr, 15, 1024, &r);
    const bool settled = r.result == PUDDLE_NET_OK; /* 404: it is a Levee from before this, or doesn't know us any more */
    puddle_net_reply_free(&r);
    return settled;
}

/* A Levee we couldn't tell, kept until we can: state/levee-moved.json. */
void keep_unsent(puddle_ctx *ctx, const puddle_levee_state *old, const std::string &note)
{
    if (!old) {
        puddle_record_remove(ctx->storage, "state", "levee-moved.json");
        return;
    }
    char seal[65];
    puddle_hex_encode(old->seal_key, 32, seal);
    const std::string rec = std::string("{\"address\":\"") + old->address.address + "\",\"id\":\"" + old->id + "\",\"seal\":\"" + seal +
                            "\",\"note\":\"" + note + "\"}";
    puddle_record_put(ctx->storage, "state", "levee-moved.json", rec.data(), rec.size());
}

/* The Levee a note or a record names. */
bool named_levee(const std::string &json, puddle_levee_state *lv)
{
    memset(lv, 0, sizeof *lv);
    const std::string address = json_str(json.data(), json.size(), "address"), id = json_str(json.data(), json.size(), "id"),
                      seal = json_str(json.data(), json.size(), "seal");
    if (id.size() != 52 || !puddle_id_valid(id.c_str()) || seal.size() != 64 || puddle_hex_decode(seal.c_str(), lv->seal_key, 32) != 0 ||
        puddle_address_parse(address.c_str(), &lv->address) != 0)
        return false;
    snprintf(lv->id, sizeof lv->id, "%s", id.c_str());
    lv->joined = 1;
    return true;
}

void send_unsent(Worker *w)
{
    char *data = nullptr;
    size_t len = 0;
    if (puddle_record_get(w->ctx->storage, "state", "levee-moved.json", &data, &len) != 0)
        return;
    const std::string rec(data, len);
    free(data);
    puddle_levee_state old;
    if (!named_levee(rec, &old) || tell_moved(w->ctx, w, old, json_str(rec.data(), rec.size(), "note")))
        keep_unsent(w->ctx, nullptr, "");
}

/* Another of the owner's devices relays through another Levee now: so do we. It knows us there already, so no token. */
void follow(Worker *w, const puddle_levee_state &lv, const std::string &note)
{
    unsigned char key[PP_HISTORY_KEY_LEN];
    std::string sealed(note.size(), '\0'), plain;
    size_t n = 0;
    puddle_levee_state to;
    if (puddle_identity_copy_key(w->ctx->identity, key) != 0 ||
        puddle_base64_decode(note.c_str(), (unsigned char *)sealed.data(), sealed.size(), &n) != 0)
        return;
    sealed.resize(n);
    if (!puddle_copy_open(key, sealed, plain) || !named_levee(plain, &to) || !strcmp(to.id, lv.id))
        return;
    char err[300];
    puddle_levee_state fresh;
    if (attach(w->ctx, w, to.address, to.id, to.seal_key, "", &fresh, err, sizeof err) != 0) {
        puddle_log(PUDDLE_LOG_WARN, "levee: another of your devices moved to %s, which we can't join: %s", to.address.address, err);
        return;
    }
    fresh.after = 0;
    fresh.joined_ms = puddle_ctx_now_ms(w->ctx);
    puddle_levee_state now;
    if (!puddle_levee_current(&now) || strcmp(now.id, lv.id) || puddle_levee_save(w->ctx->storage, &fresh) != 0)
        return; /* the owner changed it here meanwhile */
    puddle_log(PUDDLE_LOG_INFO, "levee: moved to %s, as another of your devices did", fresh.address.address);
    w->attached = true;
    w->peers_sent.clear();
    w->moved_seen = 0;
    w->moved_tried = 0;
    puddle_sync_resume(w->ctx);
}

/* Who may reach us, as the Levee is told: everyone with a stream we'd take requests from, and our phones. */
std::string peers_json(puddle_ctx *ctx)
{
    std::string out = "{\"peers\":[";
    puddle_stream *sl;
    size_t sn;
    bool first = true;
    if (ctx->streams && puddle_streams_list((puddle_streams *)ctx->streams, &sl, &sn) == 0) {
        for (size_t i = 0; i < sn; i++) {
            if (!sl[i].chain || sl[i].provisional || sl[i].state == PUDDLE_STREAM_CLOSED ||
                puddle_streams_is_blocked((puddle_streams *)ctx->streams, sl[i].id))
                continue;
            size_t cap = sl[i].chain_len * 2 + 200 + PUDDLE_STREAM_MAX_ADDRS * (PUDDLE_ADDR_MAX + 8) + 300;
            std::string one(cap, '\0');
            puddle_jw w;
            puddle_jw_init(&w, one.data(), one.size());
            puddle_jw_object(&w);
            puddle_jw_str(&w, "id", sl[i].id);
            puddle_jw_key(&w, "chain");
            puddle_jw_string_n(&w, sl[i].chain, sl[i].chain_len);
            /* where they are and which Levee answers for them, from their newest address record: so our Levee can tell them
             * it gave up on something of theirs, and take such a notice from their Levee (spec/06, "When the Levee gives up") */
            puddle_jw_key(&w, "addresses");
            puddle_jw_array(&w);
            for (int a = 0; a < sl[i].naddr; a++)
                puddle_jw_string(&w, sl[i].addresses[a]);
            puddle_jw_end_array(&w);
            unsigned char lk[32];
            if (sl[i].levee_id[0] && strlen(sl[i].levee_key) == 64 && puddle_hex_decode(sl[i].levee_key, lk, 32) == 0) {
                char k64[64];
                puddle_base64_encode(lk, 32, k64, sizeof k64);
                puddle_jw_key(&w, "levee");
                puddle_jw_object(&w);
                puddle_jw_str(&w, "id", sl[i].levee_id);
                puddle_jw_str(&w, "key", k64);
                puddle_jw_end_object(&w);
            }
            puddle_jw_end_object(&w);
            size_t n = puddle_jw_finish(&w);
            if (!n)
                continue;
            out += first ? "" : ",";
            out.append(one.data(), n);
            first = false;
        }
        puddle_stream_list_free(sl, sn);
    }
    out += "],\"devices\":[";
    puddle_device *dl;
    size_t dn;
    first = true;
    if (ctx->devices && puddle_devices_list((puddle_devices *)ctx->devices, &dl, &dn) == 0) {
        for (size_t i = 0; i < dn; i++) {
            char key[64];
            puddle_base64_encode(dl[i].pub, 32, key, sizeof key);
            out += std::string(first ? "" : ",") + "{\"id\":\"" + dl[i].id + "\",\"key\":\"" + key + "\"}";
            first = false;
        }
        free(dl);
    }
    out += "]";
    if (char *pool = puddle_pools_callers(ctx)) { /* not friends of ours: let in for /pool/v1/ only */
        out += std::string(",\"pool\":[") + pool + "]";
        free(pool);
    }
    out += "}";
    return out;
}

/* A file answer, read (and sealed, when it is) into memory: what the server would have sent after the head. */
bool collect_big(puddle_big *big, std::string &out)
{
    if (big->data) {
        out.append((const char *)big->data, big->len);
        free(big->data);
        big->data = nullptr;
        return true;
    }
    if (!big->has_file)
        return true;
    bool ok = true;
    int64_t left = big->file_len, at = big->file_off;
    if (left > (int64_t)RESPONSE_MAX * 8)
        ok = false;
    std::string piece(PUDDLE_SEAL_RECORD, '\0'), sealed(PUDDLE_SEAL_RECORD + PUDDLE_SEAL_TAG_LEN, '\0');
    for (uint64_t i = big->first_record; ok && left > 0; i++) {
        size_t want = left < (int64_t)PUDDLE_SEAL_RECORD ? (size_t)left : PUDDLE_SEAL_RECORD, got = 0;
        while (got < want) {
            int64_t n = puddle_reader_read(big->reader, at + (int64_t)got, piece.data() + got, want - got);
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        if (got != want) {
            ok = false;
            break;
        }
        if (big->sealed) {
            if (puddle_seal_record(big->seal_key, i, big->seal_status, i == big->final_record, piece.data(), want, (unsigned char *)sealed.data()) != 0) {
                ok = false;
                break;
            }
            out.append(sealed.data(), want + PUDDLE_SEAL_TAG_LEN);
        } else {
            out.append(piece.data(), want);
        }
        left -= (int64_t)want;
        at += (int64_t)want;
        if (big->sealed && i == big->final_record)
            break;
    }
    puddle_reader_close(big->reader);
    big->has_file = 0;
    return ok;
}

std::string header_of(const char *head, size_t hl, const char *name)
{
    size_t nl = strlen(name);
    for (const char *l = (const char *)memchr(head, '\n', hl); l && l < head + hl; l = (const char *)memchr(l + 1, '\n', head + hl - l - 1)) {
        if ((size_t)(head + hl - (l + 1)) > nl && !strncasecmp(l + 1, name, nl)) {
            const char *v = l + 1 + nl;
            while (*v == ' ')
                v++;
            const char *e = v;
            while (e < head + hl && *e != '\r' && *e != '\n')
                e++;
            return std::string(v, (size_t)(e - v));
        }
    }
    return "";
}

/* Tell the Levee who may reach us, when that has changed. */
void send_peers(Worker *w, const puddle_levee_state &lv)
{
    std::string peers = peers_json(w->ctx);
    if (peers == w->peers_sent)
        return;
    puddle_net_reply r;
    levee_call(w, lv, "POST", "/levee/v1/peers", peers, true, "", nullptr, 20, 0, &r);
    if (r.result == PUDDLE_NET_OK && r.status == 204)
        w->peers_sent = peers;
    else if (r.result == PUDDLE_NET_OK && r.status == 404)
        w->attached = false;
    puddle_net_reply_free(&r);
}

/* One item from the inbox: run it as if it had come here, and for a live one post the answer back. */
void handle_item(Worker *w, const puddle_levee_state &lv, const char *j, size_t n)
{
    puddle_span hv, v;
    int64_t num = 0, received = 0;
    if (puddle_json_member(j, n, "n", &v) != 0 || puddle_json_int64(v, &num) != 0)
        return;
    if (puddle_json_member(j, n, "file_done", &hv) == 0) {
        std::string file = json_str(hv.p, hv.len, "file"), by = json_str(hv.p, hv.len, "by");
        puddle_log(PUDDLE_LOG_DEBUG, "levee: %.12s… has fetched a file we left there", by.c_str());
        puddle_file_note_delivered(w->ctx, file.c_str(), by.c_str()); /* as if from us: asking again needs the owner's yes */
        return;
    }
    if (puddle_json_member(j, n, "dropped", &hv) == 0) { /* our Levee gave up on it before we came back: tell the owner */
        std::string from = json_str(hv.p, hv.len, "from"), target = json_str(hv.p, hv.len, "target");
        int64_t at = 0;
        if (puddle_json_member(hv.p, hv.len, "received", &v) == 0)
            puddle_json_int64(v, &at);
        if (puddle_id_valid(from.c_str())) {
            puddle_log(PUDDLE_LOG_INFO, "levee: something %.12s… sent while we were away expired there before we came back", from.c_str());
            puddle_levee_note_dropped(w->ctx->storage, from.c_str(), target.c_str(), at, puddle_ctx_now_ms(w->ctx));
        }
        return;
    }
    bool live = puddle_json_member(j, n, "live", &v) == 0 && v.len == 4 && !memcmp(v.p, "true", 4);
    if (puddle_json_member(j, n, "received", &v) == 0)
        puddle_json_int64(v, &received);
    puddle_request req;
    memset(&req, 0, sizeof req);
    std::string method = json_str(j, n, "method"), target = json_str(j, n, "target");
    if ((method != "GET" && method != "POST") || target.empty() || target[0] != '/' || target.size() >= sizeof req.target)
        return;
    snprintf(req.method, sizeof req.method, "%s", method.c_str());
    snprintf(req.target, sizeof req.target, "%s", target.c_str());
    snprintf(req.path, sizeof req.path, "%s", target.substr(0, target.find('?')).c_str());
    if (puddle_json_member(j, n, "headers", &hv) == 0) {
        snprintf(req.signature, sizeof req.signature, "%s", json_str(hv.p, hv.len, "X-Puddle-Signature").c_str());
        snprintf(req.seal, sizeof req.seal, "%s", json_str(hv.p, hv.len, "X-Puddle-Seal").c_str());
        snprintf(req.range, sizeof req.range, "%s", json_str(hv.p, hv.len, "Range").c_str());
        snprintf(req.content_type, sizeof req.content_type, "%s", json_str(hv.p, hv.len, "Content-Type").c_str());
    }
    req.received_ms = live ? 0 : received;

    std::string body;
    std::string b64 = json_str(j, n, "body");
    if (!b64.empty()) {
        body.assign(b64.size() / 4 * 3 + 3, '\0');
        size_t bl = 0;
        if (puddle_base64_decode(b64.c_str(), (unsigned char *)body.data(), body.size(), &bl) != 0)
            return;
        body.resize(bl);
    } else if (puddle_json_member(j, n, "body_size", &v) == 0) {
        puddle_net_reply r;
        levee_call(w, lv, "GET", "/levee/v1/inbox/" + std::to_string(num) + "/body", "", false, "", nullptr, 60, INBOX_MAX * 4, &r);
        if (r.result != PUDDLE_NET_OK || r.status != 200 || !r.body) {
            puddle_net_reply_free(&r);
            return;
        }
        body.assign(r.body, r.body_len);
        puddle_net_reply_free(&r);
    }
    req.content_length = body.size();

    std::string out(RESPONSE_MAX, '\0');
    int status = 0;
    puddle_big big;
    memset(&big, 0, sizeof big);
    size_t len = puddle_router_handle_big(w->router, &req, 0, (const unsigned char *)body.data(), body.size(), out.data(), out.size(), &status, &big);
    if (!live) { /* answered already, by the Levee's custody receipt */
        std::string drop;
        collect_big(&big, drop);
        return;
    }
    size_t hend = std::string_view(out.data(), len).find("\r\n\r\n"); /* no memmem on Windows */
    if (hend == std::string_view::npos) {
        std::string drop;
        collect_big(&big, drop);
        return;
    }
    size_t hl = hend + 4;
    std::string answer(out.data() + hl, len - hl);
    if (!collect_big(&big, answer))
        return;
    /* someone has just joined a Pool we seed: their next request is at once, so the Levee hears of them before they hear back */
    if (status == 200 && !strncmp(req.path, "/pool/v1/", 9) && std::string_view(req.path).ends_with("/join"))
        send_peers(w, lv);
    std::string extra = "X-Levee-Status: " + std::to_string(status) + "\r\n";
    std::string receipt = header_of(out.data(), hl, "X-Puddle-Receipt:"), range = header_of(out.data(), hl, "Content-Range:"),
                type = header_of(out.data(), hl, "Content-Type:");
    if (!receipt.empty())
        extra += "X-Puddle-Receipt: " + receipt + "\r\n";
    if (!range.empty())
        extra += "Content-Range: " + range + "\r\n";
    puddle_net_reply r;
    levee_call(w, lv, "POST", "/levee/v1/answer/" + std::to_string(num), answer, false, extra,
               type.empty() ? "application/octet-stream" : type.c_str(), 60, 1024, &r);
    puddle_net_reply_free(&r);
}

/* Leave a file at the Levee: its hashes and each chunk, sealed under its key, then who may fetch it. true when it is there. */
bool upload_file(Worker *w, const puddle_levee_state &lv, const Worker::FileJob &job)
{
    puddle_files *files = (puddle_files *)w->ctx->files;
    int64_t size = 0;
    unsigned char *hashes = nullptr;
    uint32_t count = 0;
    if (!files || puddle_files_chunk_list(files, job.file.c_str(), &size, &hashes, &count) != 0)
        return false;
    std::string plain(8, '\0');
    for (int i = 0; i < 8; i++)
        plain[i] = (char)((uint64_t)size >> (56 - 8 * i));
    plain.append((const char *)hashes, (size_t)count * 32);
    free(hashes);
    auto put = [&](const std::string &piece, uint64_t index, const unsigned char *data, size_t len) {
        std::string sealed(pp_seal_answer_len(len), '\0');
        if (pp_seal_piece(job.key.data(), index, 0, data, len, (unsigned char *)sealed.data()) != 0)
            return false;
        puddle_net_reply r;
        levee_call(w, lv, "POST", "/levee/v1/files/" + job.file + "/" + piece, sealed, false, "", "application/octet-stream", 120, 1024, &r);
        bool ok = r.result == PUDDLE_NET_OK && r.status == 204;
        if (!ok)
            puddle_log(PUDDLE_LOG_WARN, "levee: cannot leave a file there: %s", r.result == PUDDLE_NET_OK ? ("HTTP " + std::to_string(r.status)).c_str() : r.reason);
        puddle_net_reply_free(&r);
        return ok;
    };
    if (!put("hashes", PP_PIECE_HASHES, (const unsigned char *)plain.data(), plain.size()))
        return false;
    for (uint32_t n = 0; n < count; n++) {
        unsigned char *data = nullptr;
        size_t len = 0;
        if (puddle_files_read_chunk(files, job.file.c_str(), n, &data, &len) != 0)
            return false;
        bool ok = put(std::to_string(n), n, data, len);
        free(data);
        if (!ok)
            return false;
    }
    std::string ready = "{\"for\":[";
    for (size_t i = 0; i < job.for_whom.size(); i++)
        ready += (i ? ",\"" : "\"") + job.for_whom[i] + "\"";
    ready += "]}";
    puddle_net_reply r;
    levee_call(w, lv, "POST", "/levee/v1/files/" + job.file + "/ready", ready, true, "", nullptr, 30, 1024, &r);
    bool ok = r.result == PUDDLE_NET_OK && r.status == 204;
    puddle_net_reply_free(&r);
    return ok;
}

void wait_for(Worker *w, int ms)
{
    std::unique_lock<std::mutex> lk(w->mu);
    w->cv.wait_for(lk, std::chrono::milliseconds(ms), [w] { return w->stop || w->kick; });
    w->kick = false;
}

void run(Worker *w)
{
    int backoff = 1000;
    bool told_failed = false;
    while (true) {
        {
            std::lock_guard<std::mutex> g(w->mu);
            if (w->stop)
                return;
        }
        puddle_levee_state lv;
        if (!puddle_levee_current(&lv)) {
            w->attached = false;
            w->peers_sent.clear();
            wait_for(w, 5000);
            continue;
        }
        if (!w->attached) {
            char err[300];
            puddle_levee_state fresh;
            if (attach(w->ctx, w, lv.address, lv.id, lv.seal_key, "", &fresh, err, sizeof err) == 0) {
                fresh.after = lv.after;
                fresh.joined_ms = lv.joined_ms;
                fresh.address = lv.address;
                puddle_levee_state now;
                if (puddle_levee_current(&now) && !strcmp(now.id, lv.id))
                    puddle_levee_save(w->ctx->storage, &fresh);
                w->attached = true;
                w->peers_sent.clear();
                backoff = 1000;
                told_failed = false;
                puddle_log(PUDDLE_LOG_INFO, "levee: attached to %s", lv.address.address);
            } else {
                if (!told_failed)
                    puddle_log(PUDDLE_LOG_WARN, "levee: cannot attach to %s: %s", lv.address.address, err);
                told_failed = true;
                wait_for(w, backoff);
                backoff = backoff < 60000 ? backoff * 2 : 60000;
                continue;
            }
        }
        send_peers(w, lv);
        send_unsent(w);
        for (;;) { /* files to leave there, before waiting on the inbox */
            Worker::FileJob job;
            {
                std::lock_guard<std::mutex> g(w->mu);
                if (w->files.empty() || w->stop)
                    break;
                job = w->files.front();
                w->files.pop_front();
            }
            if (!upload_file(w, lv, job))
                puddle_log(PUDDLE_LOG_INFO, "levee: a file wasn't left there; friends fetch it from here instead");
        }
        puddle_net_reply r;
        const std::string heard = w->moved_seen ? "X-Puddle-Moved: " + std::to_string(w->moved_seen) + "\r\n" : "";
        levee_call(w, lv, "GET", "/levee/v1/inbox?after=" + std::to_string(lv.after), "", false, device_headers(w->ctx) + heard, nullptr, 40,
                   INBOX_MAX, &r);
        {
            std::lock_guard<std::mutex> g(w->mu);
            if (w->stop) {
                puddle_net_reply_free(&r);
                return;
            }
        }
        if (r.result != PUDDLE_NET_OK || r.status != 200 || !r.body) {
            if (r.result == PUDDLE_NET_OK && r.status == 404)
                w->attached = false; /* it doesn't know us (any more): attach again */
            puddle_net_reply_free(&r);
            wait_for(w, backoff);
            backoff = backoff < 30000 ? backoff * 2 : 30000;
            continue;
        }
        backoff = 1000;
        puddle_span items, it;
        size_t cur = 0;
        uint64_t last = lv.after, moved_n = 0;
        std::string note;
        if (puddle_json_valid_object(r.body, r.body_len) && puddle_json_member(r.body, r.body_len, "moved", &items) == 0) {
            puddle_span v;
            int64_t num = 0;
            if (puddle_json_member(items.p, items.len, "n", &v) == 0 && puddle_json_int64(v, &num) == 0 && num > 0)
                moved_n = (uint64_t)num;
            note = json_str(items.p, items.len, "note");
        }
        if (puddle_json_valid_object(r.body, r.body_len) && puddle_json_member(r.body, r.body_len, "items", &items) == 0) {
            while (puddle_json_array_next(items, &cur, &it) == 1) {
                puddle_span v;
                int64_t num = 0;
                if (puddle_json_member(it.p, it.len, "n", &v) == 0 && puddle_json_int64(v, &num) == 0 && num > 0 && (uint64_t)num > last)
                    last = (uint64_t)num;
                handle_item(w, lv, it.p, it.len);
            }
        }
        puddle_net_reply_free(&r);
        if (last != lv.after) {
            puddle_levee_state now;
            if (puddle_levee_current(&now) && !strcmp(now.id, lv.id)) {
                now.after = last;
                puddle_levee_save(w->ctx->storage, &now);
                lv.after = last;
            }
        }
        /* what was here for us is taken: now go where the others went, trying again now and then if that fails */
        if (moved_n && (moved_n != w->moved_seen || puddle_ctx_now_ms(w->ctx) - w->moved_tried > 60000)) {
            w->moved_seen = moved_n;
            w->moved_tried = puddle_ctx_now_ms(w->ctx);
            follow(w, lv, note);
        }
    }
}

int join(puddle_ctx *ctx, const char *link, char *err, size_t errlen)
{
    puddle_levee_link l;
    if (puddle_levee_link_parse(link, &l) != 0) {
        snprintf(err, errlen, "that isn't a Levee's join link (levee://…)");
        return -1;
    }
    puddle_levee_state st, old;
    const bool had = puddle_levee_current(&old);
    if (attach(ctx, nullptr, l.address, l.id, l.seal_key, l.token, &st, err, errlen) != 0)
        return -1;
    st.after = 0;
    st.joined_ms = puddle_ctx_now_ms(ctx);
    if (puddle_levee_save(ctx->storage, &st) != 0) {
        snprintf(err, errlen, "cannot save the Levee");
        return -1;
    }
    puddle_log(PUDDLE_LOG_INFO, "levee: joined %s; our address is its now", st.address.address);
    Worker *w = (Worker *)ctx->levee_worker;
    /* there is one relay for all the owner's devices: this one is it now, and the old one tells those still on it */
    tell_moved(ctx, nullptr, st, "");
    keep_unsent(ctx, nullptr, "");
    if (had && strcmp(old.id, st.id)) {
        const std::string note = moved_note(ctx, st);
        if (!note.empty() && !tell_moved(ctx, nullptr, old, note))
            keep_unsent(ctx, &old, note);
    }
    if (w) {
        std::lock_guard<std::mutex> g(w->mu);
        w->attached = false; /* attach again from the thread, which then holds the inbox */
        w->moved_seen = 0;
        if (w->sock != PUDDLE_SOCK_NONE)
            puddle_sock_cut(w->sock); /* it may be waiting on the one left behind */
        w->kick = true;
        w->cv.notify_all();
    }
    puddle_sync_resume(ctx); /* friends are told our new address, and which Levee answers for us */
    return 0;
}

int leave(puddle_ctx *ctx, char *err, size_t errlen)
{
    (void)err;
    (void)errlen;
    puddle_levee_state lv;
    if (!puddle_levee_current(&lv))
        return 0;
    Worker *w = (Worker *)ctx->levee_worker;
    puddle_net_reply r;
    Worker none;
    none.ctx = ctx;
    levee_call(w ? w : &none, lv, "POST", "/levee/v1/detach", "", false, "", nullptr, 15, 0, &r);
    puddle_net_reply_free(&r);
    puddle_levee_state off;
    memset(&off, 0, sizeof off);
    puddle_levee_save(ctx->storage, &off);
    if (w) {
        std::lock_guard<std::mutex> g(w->mu);
        w->attached = false;
        if (w->sock != PUDDLE_SOCK_NONE)
            puddle_sock_cut(w->sock);
        w->kick = true;
        w->cv.notify_all();
    }
    puddle_log(PUDDLE_LOG_INFO, "levee: left %s", lv.address.address);
    puddle_sync_resume(ctx); /* friends are told where we are without it */
    return 0;
}

void offer_file(puddle_ctx *ctx, const char *file, const unsigned char key[32], const char *const *for_ids, size_t n)
{
    Worker *w = (Worker *)ctx->levee_worker;
    if (!w || !file || !n)
        return;
    Worker::FileJob job;
    job.file = file;
    memcpy(job.key.data(), key, 32);
    for (size_t i = 0; i < n; i++)
        job.for_whom.push_back(for_ids[i]);
    std::lock_guard<std::mutex> g(w->mu);
    w->files.push_back(std::move(job));
    w->kick = true;
    w->cv.notify_all();
    if (w->sock != PUDDLE_SOCK_NONE)
        puddle_sock_cut(w->sock); /* stop waiting on the inbox: it goes now, and the inbox is asked again after */
}

/* A request of ours to `peer`'s Levee (at their address), signed for them; neither sealed nor signed for in return: what it
 * carries is sealed under the file's key, and checked against the file's id. */
void at_their_levee(puddle_ctx *ctx, const puddle_address &addr, const char *peer, const char *method, const std::string &target,
                    size_t max, puddle_net_reply *r)
{
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    o.total_timeout_s = 60;
    o.io_timeout_s = 30;
    o.max_body = max;
    puddle_net_request(&addr, method, target.c_str(), nullptr, 0, ctx->identity, peer, &o, r);
}

void file_fetched(puddle_ctx *ctx, const char *sender, const char *file)
{
    char lid[53];
    unsigned char lkey[32];
    puddle_stream st;
    if (!ctx->streams || !puddle_streams_levee(ctx->streams, sender, lid, lkey) ||
        puddle_streams_get((puddle_streams *)ctx->streams, sender, &st) != 0)
        return;
    puddle_address addr;
    bool have = st.naddr > 0 && puddle_address_parse(st.addresses[0], &addr) == 0;
    puddle_stream_free(&st);
    if (!have)
        return;
    puddle_net_reply r;
    at_their_levee(ctx, addr, sender, "POST", std::string("/levee/v1/files/") + file + "/done", 1024, &r);
    puddle_net_reply_free(&r);
}

int attached(puddle_ctx *ctx)
{
    Worker *w = (Worker *)ctx->levee_worker;
    return w && w->attached;
}

} // namespace

void puddle_levee_worker_start(puddle_ctx *ctx, const puddle_router *router)
{
    if (!ctx->config || !ctx->identity)
        return;
    Worker *w = new Worker;
    w->ctx = ctx;
    w->router = router;
    ctx->levee_worker = w;
    ctx->levee_join = join;
    ctx->levee_leave = leave;
    ctx->levee_attached = attached;
    ctx->levee_offer_file = offer_file;
    ctx->levee_file_fetched = file_fetched;
    w->thread = std::thread(run, w);
}

void puddle_levee_worker_stop(puddle_ctx *ctx)
{
    Worker *w = (Worker *)ctx->levee_worker;
    if (!w)
        return;
    {
        std::lock_guard<std::mutex> g(w->mu);
        w->stop = true;
        if (w->sock != PUDDLE_SOCK_NONE)
            puddle_sock_cut(w->sock);
        w->cv.notify_all();
    }
    if (w->thread.joinable())
        w->thread.join();
    ctx->levee_worker = nullptr;
    ctx->levee_join = nullptr;
    ctx->levee_leave = nullptr;
    ctx->levee_attached = nullptr;
    ctx->levee_offer_file = nullptr;
    delete w;
}

/* ---- fetching a file that waits at its sender's Levee ---- */

void puddle_levee_fetch(void *user, const char *peer, const char *path, size_t max, puddle_net_reply *reply)
{
    puddle_levee_fetcher *f = (puddle_levee_fetcher *)user;
    puddle_ctx *ctx = f->ctx;
    /* /stream/v1/files/<file>/chunks[/<n>]?chat=<chat>&message=<message> */
    static const char pre[] = "/stream/v1/files/";
    std::string p = path, file, rest, chat, message;
    char lid[53];
    unsigned char lkey[32], key[32];
    if (p.compare(0, sizeof pre - 1, pre) == 0 && p.size() > sizeof pre - 1 + 64) {
        file = p.substr(sizeof pre - 1, 64);
        size_t q = p.find('?');
        rest = p.substr(sizeof pre - 1 + 64, q == std::string::npos ? std::string::npos : q - (sizeof pre - 1 + 64));
        if (q != std::string::npos) {
            char vals[2][PUDDLE_QUERY_VALUE_MAX];
            static const char *const keys[] = { "chat", "message" };
            if (puddle_query_parse(p.c_str(), keys, 2, vals) == 0)
                chat = vals[0], message = vals[1];
        }
    }
    bool hashes = rest == "/chunks", chunk = rest.compare(0, 8, "/chunks/") == 0 && rest.size() > 8;
    puddle_stream st;
    puddle_address addr;
    bool have_addr = false;
    if ((hashes || chunk) && !chat.empty() && ctx->streams && puddle_streams_levee(ctx->streams, peer, lid, lkey) &&
        puddle_file_key(ctx, chat.c_str(), message.c_str(), file.c_str(), key) &&
        puddle_streams_get((puddle_streams *)ctx->streams, peer, &st) == 0) {
        have_addr = st.naddr > 0 && puddle_address_parse(st.addresses[0], &addr) == 0;
        puddle_stream_free(&st);
    }
    if (have_addr) {
        std::string piece = hashes ? "hashes" : rest.substr(8);
        uint64_t index = hashes ? PP_PIECE_HASHES : strtoull(piece.c_str(), nullptr, 10);
        puddle_net_reply r;
        at_their_levee(ctx, addr, peer, "GET", "/levee/v1/files/" + file + "/" + piece, pp_seal_answer_len(max + 8) + 64, &r);
        if (r.result == PUDDLE_NET_OK && r.status == 200 && r.body) {
            std::string plain(r.body_len, '\0');
            size_t pl = 0;
            if (pp_open_piece(key, index, 0, (const unsigned char *)r.body, r.body_len, (unsigned char *)plain.data(), &pl) == 0 &&
                (!hashes || pl >= 8)) {
                plain.resize(pl);
                if (hashes)
                    plain = plain.substr(8); /* what the route answers: the chunk hashes alone (the size is the message's) */
                memset(reply, 0, sizeof *reply);
                reply->result = PUDDLE_NET_OK;
                reply->status = 200;
                reply->body = (char *)malloc(plain.size() + 1);
                if (reply->body) {
                    memcpy(reply->body, plain.data(), plain.size());
                    reply->body[plain.size()] = '\0';
                    reply->body_len = plain.size();
                }
                puddle_net_reply_free(&r);
                return;
            }
        }
        puddle_net_reply_free(&r);
    }
    puddle_federation_fetch((void *)f->hooks, peer, path, max, reply); /* not there: from them, as always */
}
