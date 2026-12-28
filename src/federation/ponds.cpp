#include "federation/ponds.h"
#include "federation/pond_dms.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/log.h"
#include "core/identity.h"
#include "core/ponds.h"
#include "core/profile.h"
#include "events/message.h"
#include "http/client.h"
#include "http/reqsig.h"
#include "platform/clock.h"
#include "platform/fsutil.h"
#include "storage/files.h"
#include "storage/media.h"

#include <puddle_proto.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <openssl/rand.h>

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <set>
#include <sstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#define HISTORY_PAGE 50
#define EVENTS_MAX_BODY (16u << 20)  /* 200 events, each up to a message or a member with a profile */
#define MEMBERS_MAX_BODY (64u << 20)
#define BACKOFF_MAX_S 60
#define MOVE_RETRY_MS (10 * 60 * 1000LL)            /* how often an address the Pond puts first is tried again when it didn't answer */
#define FETCH_REST_S 60                            /* how often the fetcher looks again when nothing wakes it */
#define ASKED_KEEP_MS (7LL * 24 * 3600 * 1000)     /* a file the owner asked for is kept this long past its message's */

/* ---------------------------------------------------------------- one call */

namespace {

/* Who may cut a call short, and who must answer it. */
struct Call {
    const unsigned char *pond_key = nullptr; /* its signing key: the answer must carry its receipt (NULL when joining: not known yet) */
    const unsigned char *seal_key = nullptr; /* its sealing key: what the request is sealed to (spec/09) */
    std::mutex *mu = nullptr;
    puddle_sock *sock = nullptr;
    const bool *stopping = nullptr;
};

} // namespace

static void on_socket(void *u, puddle_sock s)
{
    Call *c = (Call *)u;
    if (!c->mu)
        return;
    std::lock_guard<std::mutex> g(*c->mu);
    *c->sock = s;
    if (s != PUDDLE_SOCK_NONE && *c->stopping)
        puddle_sock_cut(s);
}

/* A signed request to a Pond. */
static void pond_call(puddle_ctx *ctx, const puddle_address *addr, const char *recipient, const char *method, const std::string &target,
                      const std::string &body, size_t max_body, int total_s, Call *call, puddle_net_reply *out)
{
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    o.connect_timeout_s = 8;
    o.io_timeout_s = total_s > 30 ? total_s : 15;
    o.total_timeout_s = total_s;
    o.max_body = max_body;
    o.peer_pub = call->pond_key; /* believed only with its receipt */
    o.seal_pub = call->seal_key; /* and private whatever carries it, a reverse proxy included */
    o.on_socket = on_socket;
    o.user = call;
    puddle_net_request(addr, method, target.c_str(), body.empty() ? NULL : body.data(), body.size(), ctx->identity, recipient, &o, out);
}

static std::string chain_json(puddle_ctx *ctx)
{
    size_t len;
    char *chain = puddle_identity_chain(ctx->identity, &len);
    if (!chain)
        return "";
    std::string buf(len * 2 + 64, '\0');
    puddle_jw w;
    puddle_jw_init(&w, buf.data(), buf.size());
    puddle_jw_string_n(&w, chain, len);
    free(chain);
    size_t n = puddle_jw_finish(&w);
    return n ? buf.substr(0, n) : "";
}

/* The profile the owner chose for "pond:<id>" (`place`), or `profile_id`: 0, or -1 for none. */
static int profile_for(puddle_ctx *ctx, const char *place, const char *profile_id, puddle_profile *p)
{
    if (!ctx->profiles)
        return -1;
    return (profile_id ? puddle_profiles_get(ctx->profiles, profile_id, p) : puddle_profile_for_place(ctx->profiles, ctx->assignments, place, p)) == 0
               ? 0
               : -1;
}

/* {"profile": ...}: what the owner chose for "pond:<id>" (`place`), or null. Of its pictures, only those in `sent` go: the ones
 * the Pond has been sent (docs/ponds.md, "Pictures"); the rest it could not show. */
static void write_profile(puddle_ctx *ctx, const char *place, const char *profile_id, puddle_jw *w, const std::set<std::string> &sent = {})
{
    puddle_profile p;
    puddle_jw_key(w, "profile");
    if (profile_for(ctx, place, profile_id, &p) != 0) {
        puddle_jw_null(w);
        return;
    }
    for (puddle_media *m : {&p.avatar, &p.banner, &p.background})
        if (!sent.count(m->hash))
            m->hash[0] = '\0';
    puddle_jw_object(w);
    puddle_profile_write_fields(w, &p);
    puddle_jw_end_object(w);
    puddle_profile_free(&p);
}

/* The `error` a Pond answered with, if it is one we pass on; else `fallback`. */
static const char *pond_error(const puddle_net_reply *r, const char *fallback)
{
    static const char *const KNOWN[] = {"no_channel", "bad_text", "slow_down", "bad_query", "files_off", "too_large", "no_file", "no_chunk",
                                         "no_session", "full", "bad_sdp", "muted", "no_member", "not_accepted", "dms_off", "away",
                                         "not_asked", "bad_part", "too_many_new", "bad_reply", "file_type"};
    puddle_span v;
    char e[32];
    if (r->body && puddle_json_member(r->body, r->body_len, "error", &v) == 0 && puddle_json_string(v, e, sizeof e) == 0)
        for (const char *k : KNOWN)
            if (!strcmp(e, k))
                return k;
    return fallback;
}

/* A 404 that is not about a channel is the Pond's answer to someone it does not know: it no longer has us as a member. That
 * answer is the one it leaves unsigned (a receipt never goes to a stranger), but it comes sealed under our request's key, which
 * only the holder of the Pond's sealing key could do (spec/09): so it is the Pond's. A plain 404 could be anyone's. */
static bool refused(const puddle_net_reply *r)
{
    const char *e = pond_error(r, "");
    bool answered = r->result == PUDDLE_NET_OK || (r->result == PUDDLE_NET_NOT_PROVEN && r->proof == PUDDLE_RECEIPT_MISSING && r->opened);
    return answered && r->status == 404 && strcmp(e, "no_channel") != 0 && strcmp(e, "no_file") != 0 && strcmp(e, "no_chunk") != 0 &&
           strcmp(e, "no_session") != 0 && strcmp(e, "no_member") != 0 && strcmp(e, "not_asked") != 0; /* a member gone; a piece not asked for */ /* a voice session it no longer has (the Pond's docs/voice.md) */
}

/* A call to a Pond we are in (the protocol's spec/05 and spec/09): sealed to its sealing key, and believed only with its receipt.
 * No certificate is looked at, so a Pond behind a reverse proxy, or with a certificate renewed every day, is reached the same. */
static void member_call(puddle_ctx *ctx, puddle_pond_conn &conn, const char *method, const std::string &target, const std::string &body,
                        size_t max_body, int total_s, Call &call, puddle_net_reply *r)
{
    call.pond_key = conn.key;
    call.seal_key = conn.seal_key;
    pond_call(ctx, &conn.address, conn.id, method, target, body, max_body, total_s, &call, r);
    /* it has replaced its key and we missed it (pond#58): it couldn't read what we said, so nothing was done, and we say it again */
    if (r->status == 421 && r->result == PUDDLE_NET_NOT_PROVEN && r->body &&
        puddle_ponds_key_changed(ctx->ponds, conn.id, r->body, r->body_len) == 0) {
        puddle_pond_conn now;
        if (puddle_ponds_conn(ctx->ponds, conn.id, &now) != 0)
            return;
        memcpy(conn.key, now.key, sizeof conn.key);
        memcpy(conn.seal_key, now.seal_key, sizeof conn.seal_key);
        puddle_net_reply_free(r);
        memset(r, 0, sizeof *r);
        pond_call(ctx, &conn.address, conn.id, method, target, body, max_body, total_s, &call, r);
    }
}

/* What is at a Pond's address that couldn't answer as it: is it the Pond, locked (pond#60)? Asked without saying who asks. 0 and
 * the offer, or -1. */
static int locked_offer(puddle_ctx *ctx, const puddle_pond_conn &conn, Call &call, puddle_pond_offer *offer)
{
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    o.total_timeout_s = 15;
    o.unsigned_request = 1;
    o.on_socket = on_socket;
    o.user = &call;
    puddle_net_reply r;
    const std::string target = std::string("/unlock/v1?id=") + conn.id;
    puddle_net_request(&conn.address, "GET", target.c_str(), NULL, 0, ctx->identity, conn.id, &o, &r);
    int rc = r.result == PUDDLE_NET_OK && r.status == 200 && r.body ? puddle_ponds_locked_offer(ctx->ponds, conn.id, r.body, r.body_len, offer) : -1;
    puddle_net_reply_free(&r);
    return rc;
}

/* ---------------------------------------------------------------- the followers */

namespace {

struct Follower {
    std::string id;
    std::thread thread;
    std::mutex mu;
    std::condition_variable cv;
    puddle_sock sock = PUDDLE_SOCK_NONE;
    bool stopping = false;
    bool poked = false;        /* something to say: wake from a wait */
    bool send_profile = false; /* the owner chose another profile for it */
    bool send_keys = false;    /* our keys rolled */

    /* the fetcher: keeps the files of the kept messages here (docs/ponds.md, "Files"), in a thread of its own so a large file
     * never holds up the events */
    std::thread fetch_thread;
    std::condition_variable fetch_cv;
    puddle_sock fetch_sock = PUDDLE_SOCK_NONE;
    bool fetch_poked = false;
    std::vector<std::string> asked; /* "<file> <channel> <message>" the owner asked for, not yet noted in files.txt */
};

} // namespace

struct puddle_pond_followers {
    puddle_ctx *ctx;
    std::mutex mu;
    std::map<std::string, std::unique_ptr<Follower>> all;
};

/* Wake `f` from a wait or a request held open, to say something. */
static void poke(Follower *f)
{
    std::lock_guard<std::mutex> g(f->mu);
    f->poked = true;
    if (f->sock != PUDDLE_SOCK_NONE)
        puddle_sock_cut(f->sock);
    f->cv.notify_all();
}

/* Sleep `ms`, unless stopped or poked first. false if stopped. */
static bool rest(Follower *f, int64_t ms)
{
    std::unique_lock<std::mutex> lk(f->mu);
    f->cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return f->stopping || f->poked; });
    f->poked = false;
    return !f->stopping;
}

enum Outcome { GOT, GONE, AWAY, CERT };

/* A call from the follower: what came of it, with the reply for GOT (the caller frees it). */
static Outcome follow_call(puddle_ctx *ctx, Follower *f, const char *method, const std::string &target, const std::string &body,
                           size_t max_body, int total_s, puddle_net_reply *r, bool fetcher = false)
{
    puddle_pond_conn conn;
    memset(r, 0, sizeof *r);
    if (puddle_ponds_conn(ctx->ponds, f->id.c_str(), &conn) != 0)
        return GONE;
    if (puddle_ponds_doubted(ctx->ponds, f->id.c_str()) && target != "/pond/v1/info")
        return AWAY; /* what is there couldn't prove itself: only asked whether it can now (pond#59) */
    Call call;
    call.mu = &f->mu;
    call.sock = fetcher ? &f->fetch_sock : &f->sock;
    call.stopping = &f->stopping;
    member_call(ctx, conn, method, target, body, max_body, total_s, call, r);
    if (refused(r))
        return GONE;
    if (r->result == PUDDLE_NET_NOT_PROVEN)
        return CERT;
    if (r->result != PUDDLE_NET_OK)
        return AWAY;
    return (r->status >= 200 && r->status < 300) || r->status == 404 || r->status == 429 ? GOT : AWAY; /* 429: slow down, it is there */
}

/* The newest messages of each channel not yet held: just joined, a new channel, or after a reset. */
static Outcome fill(puddle_ctx *ctx, Follower *f)
{
    int64_t *chans;
    size_t n;
    if (puddle_ponds_unfilled(ctx->ponds, f->id.c_str(), &chans, &n) != 0)
        return GONE;
    Outcome o = GOT;
    for (size_t i = 0; i < n && o == GOT; i++) {
        puddle_net_reply r;
        std::string target = "/pond/v1/channels/" + std::to_string(chans[i]) + "/messages?limit=" + std::to_string(HISTORY_PAGE);
        o = follow_call(ctx, f, "GET", target, "", 4u << 20, 20, &r);
        if (o == GOT && r.status == 200) /* a 404 here: that channel went meanwhile */
            puddle_ponds_history(ctx->ponds, f->id.c_str(), chans[i], 0, r.body, r.body_len, HISTORY_PAGE);
        puddle_net_reply_free(&r);
    }
    free(chans);
    return o;
}

/* Fetch what a Pond is now: /info, the members, and the newest messages of each channel not yet held. */
static Outcome sync_pond(puddle_ctx *ctx, Follower *f, bool reset)
{
    puddle_net_reply r;
    Outcome o = follow_call(ctx, f, "GET", "/pond/v1/info", "", 1u << 20, 20, &r);
    if (o == GOT && (r.status != 200 || puddle_ponds_info(ctx->ponds, f->id.c_str(), r.body, r.body_len, reset) != 0))
        o = AWAY;
    puddle_net_reply_free(&r);
    if (o != GOT)
        return o;
    if (puddle_ponds_doubted(ctx->ponds, f->id.c_str()))
        puddle_ponds_set_status(ctx->ponds, f->id.c_str(), "connecting"); /* it proved itself */
    o = follow_call(ctx, f, "GET", "/pond/v1/members", "", MEMBERS_MAX_BODY, 30, &r);
    if (o == GOT && r.status == 200)
        puddle_ponds_members(ctx->ponds, f->id.c_str(), r.body, r.body_len);
    puddle_net_reply_free(&r);
    return o == GOT ? fill(ctx, f) : o;
}

/* Send the Pond the pictures of the profile it is shown, so its members can fetch them (docs/ponds.md, "Pictures"): the hashes
 * it has. A Pond without `pictures` gets none, and a picture over what a Pond keeps is left out. */
static std::set<std::string> send_pictures(puddle_ctx *ctx, Follower *f, const char *place)
{
    std::set<std::string> sent;
    puddle_profile p;
    if (!ctx->ponds || !puddle_ponds_has_feature(ctx->ponds, f->id.c_str(), "pictures") || profile_for(ctx, place, NULL, &p) != 0)
        return sent;
    for (const puddle_media *m : {&p.avatar, &p.banner, &p.background}) {
        if (!m->hash[0] || sent.count(m->hash))
            continue;
        unsigned char *bytes = NULL;
        size_t len = 0;
        char mime[40];
        if (m->size > PUDDLE_POND_PICTURE_MAX || !ctx->storage || puddle_media_read(ctx->storage, m->hash, PUDDLE_POND_PICTURE_MAX, &bytes, &len, mime) != 0) {
            puddle_log(PUDDLE_LOG_INFO, "pond %.12s…: picture %.12s… is over the %d KiB a Pond keeps (or not here); left out", f->id.c_str(),
                       m->hash, PUDDLE_POND_PICTURE_MAX >> 10);
            continue;
        }
        puddle_net_reply r;
        if (follow_call(ctx, f, "POST", "/pond/v1/pictures", std::string((const char *)bytes, len), 4096, 30, &r) == GOT && r.status == 200)
            sent.insert(m->hash);
        puddle_net_reply_free(&r);
        free(bytes);
    }
    puddle_profile_free(&p);
    return sent;
}

/* After each sync: does the Pond show the pictures of the profile we chose for it? A picture whose sending failed once (the
 * Pond away, or not taking it yet) left the profile there without it, and nothing would send it again until the profile
 * changed: so the profile goes again, with its pictures. One that is too large for a Pond is not missed. */
static void check_my_pictures(puddle_ctx *ctx, Follower *f)
{
    const char *id = f->id.c_str();
    char place[PUDDLE_PLACE_MAX], me[PUDDLE_USER_ID_LEN + 1];
    puddle_profile p;
    if (!ctx->ponds || !puddle_ponds_has_feature(ctx->ponds, id, "pictures") || puddle_ponds_me(ctx->ponds, id, me) != 0)
        return;
    puddle_place_pond(id, place);
    if (profile_for(ctx, place, NULL, &p) != 0)
        return;
    char *shown = NULL;
    size_t len = 0;
    int dms = 0;
    bool missing = false;
    if (puddle_ponds_member(ctx->ponds, id, me, &shown, &len, &dms) == 0) {
        const std::string there(shown ? shown : "", len);
        for (const puddle_media *m : {&p.avatar, &p.banner, &p.background})
            if (m->hash[0] && m->size <= PUDDLE_POND_PICTURE_MAX && there.find(m->hash) == std::string::npos)
                missing = true;
    }
    free(shown);
    puddle_profile_free(&p);
    if (missing) {
        puddle_log(PUDDLE_LOG_INFO, "pond %.12s…: it doesn't show our profile's pictures; sending them again", id);
        std::lock_guard<std::mutex> g(f->mu);
        f->send_profile = true;
    }
}

/* What the owner asked to be said to this Pond meanwhile. */
static void say_what_waits(puddle_ctx *ctx, Follower *f)
{
    bool profile, keys;
    if (puddle_ponds_doubted(ctx->ponds, f->id.c_str()))
        return;
    {
        std::lock_guard<std::mutex> g(f->mu);
        profile = f->send_profile, keys = f->send_keys;
    }
    puddle_net_reply r;
    if (keys) {
        std::string body = "{\"chain\":" + chain_json(ctx) + "}";
        if (follow_call(ctx, f, "POST", "/pond/v1/keys", body, 4096, 20, &r) == GOT) {
            std::lock_guard<std::mutex> g(f->mu);
            f->send_keys = false;
        }
        puddle_net_reply_free(&r);
    }
    if (profile) {
        char place[PUDDLE_PLACE_MAX];
        puddle_place_pond(f->id.c_str(), place);
        std::set<std::string> sent = send_pictures(ctx, f, place);
        std::string body(PUDDLE_PROFILE_JSON_MAX + 64, '\0');
        puddle_jw w;
        puddle_jw_init(&w, body.data(), body.size());
        puddle_jw_object(&w);
        write_profile(ctx, place, NULL, &w, sent);
        puddle_jw_end_object(&w);
        size_t n = puddle_jw_finish(&w);
        if (n && follow_call(ctx, f, "POST", "/pond/v1/profile", body.substr(0, n), 4096, 20, &r) == GOT && r.status / 100 == 2) {
            std::lock_guard<std::mutex> g(f->mu);
            f->send_profile = false;
        }
        puddle_net_reply_free(&r);
    }
}


/* ---------------------------------------------------------------- the fetcher: files of the kept messages (docs/ponds.md, "Files") */

/* Each file this Pond's messages hold in the file store: which message (so the store keeps it while that message is kept), and
 * until when if the owner asked for it (0: while the message is kept). In ponds/<pond>/files.txt in the data folder, a line each:
 * "<file> <channel> <message> <until>". */
struct Held {
    std::string file;
    int64_t channel = 0, message = 0, until = 0;
    std::string key() const { return file + " " + std::to_string(channel) + " " + std::to_string(message); }
};

static std::string held_path(puddle_ctx *ctx, const std::string &pond)
{
    return puddle_pond_folder(ctx->storage, pond.c_str()) + "/files.txt";
}

static std::string chat_of(const std::string &pond, int64_t channel)
{
    return "pond:" + pond + "/" + std::to_string(channel);
}

static std::map<std::string, Held> read_held(puddle_ctx *ctx, const std::string &pond)
{
    std::map<std::string, Held> out;
    char *data = NULL;
    size_t len = 0;
    if (!ctx->storage || puddle_blob_get(ctx->storage, held_path(ctx, pond).c_str(), 0, &data, &len) != 0)
        return out;
    std::istringstream in(std::string(data, len));
    free(data);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        Held h;
        if (ls >> h.file >> h.channel >> h.message >> h.until && puddle_file_id_valid(h.file.c_str()))
            out[h.key()] = h;
    }
    return out;
}

static void write_held(puddle_ctx *ctx, const std::string &pond, const std::map<std::string, Held> &held)
{
    std::string data;
    for (auto &[k, h] : held)
        data += k + " " + std::to_string(h.until) + "\n";
    if (ctx->storage && puddle_blob_exists(ctx->storage, puddle_pond_folder(ctx->storage, pond.c_str()).c_str()) == 2) /* not after leaving */
        puddle_blob_put(ctx->storage, held_path(ctx, pond).c_str(), data.data(), data.size());
}

/* The store no longer needs to keep `h`'s file for this Pond: let it go if nothing else carries it. */
static void let_go(puddle_ctx *ctx, const std::string &pond, const Held &h)
{
    std::string msg = std::to_string(h.message);
    if (puddle_files_unref(ctx->files, h.file.c_str(), chat_of(pond, h.channel).c_str(), msg.c_str()) == 0)
        puddle_files_remove(ctx->files, h.file.c_str());
}

/* Fetch one file whole from the Pond, a chunk at a time, checking each; a download that stopped picks up where it was. */
static Outcome fetch_file(puddle_ctx *ctx, Follower *f, const std::string &file, int64_t size)
{
    if (puddle_files_state(ctx->files, file.c_str(), nullptr, nullptr) == PUDDLE_FILE_WHOLE)
        return GOT;
    uint32_t count = puddle_file_chunk_count(size);
    puddle_net_reply r;
    std::string F = "/pond/v1/files/" + file + "/chunks";
    if (puddle_files_fetch_next(ctx->files, file.c_str()) < 0) { /* not begun yet */
        Outcome o = follow_call(ctx, f, "GET", F, "", (size_t)count * 32 + 64, 30, &r, true);
        bool ok = o == GOT && r.status == 200 && r.body_len == (size_t)count * 32 &&
                  puddle_files_fetch_begin(ctx->files, file.c_str(), size, (const unsigned char *)r.body, count) == 0;
        puddle_net_reply_free(&r);
        if (!ok)
            return o == GOT ? GONE : o; /* GONE here: this file only (the Pond will not give it, or not as the message says) */
    }
    for (int64_t n; (n = puddle_files_fetch_next(ctx->files, file.c_str())) >= 0;) {
        {
            std::lock_guard<std::mutex> g(f->mu);
            if (f->stopping)
                return AWAY;
        }
        Outcome o = follow_call(ctx, f, "GET", F + "/" + std::to_string(n), "", PUDDLE_FILE_CHUNK + 64, 120, &r, true);
        int rc = o == GOT && r.status == 200 ? puddle_files_fetch_put(ctx->files, file.c_str(), (uint32_t)n, (const unsigned char *)r.body, r.body_len) : 1;
        int status = r.status;
        puddle_net_reply_free(&r);
        if (o != GOT)
            return o;
        if (status == 429) { /* the Pond asks us to slow down */
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        if (rc != 0)
            return GONE;
    }
    if (puddle_files_fetch_finish(ctx->files, file.c_str()) != 0)
        return GONE;
    puddle_ponds_touch(ctx->ponds, f->id.c_str());
    return GOT;
}

/* The size of a file message `message` carries, asked of the Pond (a message older than what is kept). 0 if it does not carry it. */
static int64_t size_from_pond(puddle_ctx *ctx, Follower *f, int64_t channel, int64_t message, const std::string &file)
{
    puddle_net_reply r;
    std::string target = "/pond/v1/channels/" + std::to_string(channel) + "/messages?limit=1&before=" + std::to_string(message + 1);
    int64_t size = 0;
    if (follow_call(ctx, f, "GET", target, "", 1u << 20, 20, &r, true) == GOT && r.status == 200) {
        puddle_span all = {r.body, r.body_len}, arr, item, files, fv, v;
        size_t cur = 0, fcur = 0;
        if (r.body && puddle_json_member(all.p, all.len, "messages", &arr) == 0 && puddle_json_array_next(arr, &cur, &item) == 1 &&
            puddle_json_member(item.p, item.len, "id", &v) == 0 && puddle_json_member(item.p, item.len, "files", &files) == 0) {
            int64_t id = 0;
            puddle_json_int64(v, &id);
            while (id == message && puddle_json_array_next(files, &fcur, &fv) == 1) {
                char fid[PUDDLE_FILE_ID_LEN + 1];
                if (puddle_json_member(fv.p, fv.len, "id", &v) == 0 && puddle_json_string(v, fid, sizeof fid) == 0 && file == fid &&
                    puddle_json_member(fv.p, fv.len, "size", &v) == 0)
                    puddle_json_int64(v, &size);
            }
        }
    }
    puddle_net_reply_free(&r);
    if (size > 0)
        return size;
    /* a deleted message, or a file an edit dropped: the message log has it, for an owner who may read it (protocol 14) */
    target = "/pond/v1/channels/" + std::to_string(channel) + "/messages/" + std::to_string(message) + "/versions";
    if (follow_call(ctx, f, "GET", target, "", 1u << 20, 20, &r, true) == GOT && r.status == 200 && r.body) {
        puddle_span item = {r.body, r.body_len}, files, fv, v;
        size_t fcur = 0;
        if (puddle_json_member(item.p, item.len, "files", &files) == 0)
            while (puddle_json_array_next(files, &fcur, &fv) == 1) {
                char fid[PUDDLE_FILE_ID_LEN + 1];
                if (puddle_json_member(fv.p, fv.len, "id", &v) == 0 && puddle_json_string(v, fid, sizeof fid) == 0 && file == fid &&
                    puddle_json_member(fv.p, fv.len, "size", &v) == 0)
                    puddle_json_int64(v, &size);
            }
    }
    puddle_net_reply_free(&r);
    return size;
}

/* One look: hold the files of the kept messages (and those the owner asked for) in the store, let go of the rest, and fetch
 * what is not here yet: the owner's asks first, then the newest messages' files up to files.auto_download each. A picture
 * with a thumbnail waits to be asked for: its thumbnail is what is fetched, whatever its size unless the owner said never. */
static void fetch_round(puddle_ctx *ctx, Follower *f)
{
    const std::string &pond = f->id;
    int64_t now = puddle_wall_ms(), autodl = puddle_files_auto_download(ctx->config), max = puddle_files_max_size(ctx->config);
    std::map<std::string, Held> old = read_held(ctx, pond), now_held;
    struct Want {
        Held h;
        int64_t size;
        bool asked;
        int kind; /* PUDDLE_POND_PLAIN... */
    };
    std::vector<Want> want;
    std::vector<std::string> asked;
    {
        std::lock_guard<std::mutex> g(f->mu);
        asked.swap(f->asked);
    }
    for (auto &a : asked) {
        std::istringstream ls(a);
        Held h;
        if (!(ls >> h.file >> h.channel >> h.message))
            continue;
        h.until = now + ASKED_KEEP_MS;
        now_held[h.key()] = h;
        int64_t size = 0;
        if (h.channel == 0) /* a page's file (channel 0, the page as the message), with its size */
            ls >> size;
        else if (puddle_ponds_message_file(ctx->ponds, pond.c_str(), h.channel, h.message, h.file.c_str(), &size) != 0)
            size = size_from_pond(ctx, f, h.channel, h.message, h.file);
        if (size > 0)
            want.push_back({h, size, true, PUDDLE_POND_PLAIN});
    }
    for (auto &[k, h] : old) /* asked for before, and still within its week */
        if (h.until > now && !now_held.count(k))
            now_held[k] = h;
    struct Acc {
        std::map<std::string, Held> *held;
        std::vector<Want> *want;
    } acc{&now_held, &want};
    puddle_ponds_files(
        ctx->ponds, pond.c_str(),
        [](void *u, int64_t channel, int64_t message, const char *file, int64_t size, int kind) {
            auto *a = (Acc *)u;
            Held h;
            h.file = file, h.channel = channel, h.message = message;
            auto it = a->held->find(h.key());
            if (it == a->held->end())
                (*a->held)[h.key()] = h;
            a->want->push_back({h, size, false, kind});
            return 0;
        },
        &acc);
    for (auto &[k, h] : now_held)
        if (!old.count(k))
            puddle_files_ref(ctx->files, h.file.c_str(), chat_of(pond, h.channel).c_str(), std::to_string(h.message).c_str(), now);
    for (auto &[k, h] : old)
        if (!now_held.count(k))
            let_go(ctx, pond, h);
    write_held(ctx, pond, now_held);

    std::set<std::string> tried;
    for (auto &w : want) {
        if (tried.count(w.h.file) || w.size > max || (!w.asked && (w.kind == PUDDLE_POND_STOOD_IN || (w.kind == PUDDLE_POND_THUMB ? autodl < 0 : w.size > autodl))))
            continue;
        tried.insert(w.h.file);
        {
            std::lock_guard<std::mutex> g(f->mu);
            if (f->stopping)
                return;
        }
        Outcome o = fetch_file(ctx, f, w.h.file, w.size);
        if (o == AWAY || o == CERT)
            return; /* the Pond is away: the next look tries again */
        if (o == GONE)
            puddle_log(PUDDLE_LOG_DEBUG, "pond %.12s… would not give file %.12s…", pond.c_str(), w.h.file.c_str());
    }
}

/* The pictures the Pond shows us (its icon, its members' profile pictures) that are not here yet: fetched and kept with friends'
 * pictures, checked against what named them (docs/ponds.md, "Pictures"). */
static void fetch_pictures(puddle_ctx *ctx, Follower *f)
{
    struct Ref {
        std::string hash, mime;
        int64_t size;
    };
    std::vector<Ref> want;
    if (!puddle_ponds_has_feature(ctx->ponds, f->id.c_str(), "pictures"))
        return;
    puddle_ponds_pictures(
        ctx->ponds, f->id.c_str(),
        [](void *u, const char *hash, const char *mime, int64_t size) {
            auto *w = (std::vector<Ref> *)u;
            w->push_back({hash, mime, size});
            return 0;
        },
        &want);
    bool got = false;
    for (auto &p : want) {
        if (!ctx->storage || puddle_media_have(ctx->storage, p.hash.c_str()))
            continue;
        {
            std::lock_guard<std::mutex> g(f->mu);
            if (f->stopping)
                return;
        }
        puddle_net_reply r;
        Outcome o = follow_call(ctx, f, "GET", "/pond/v1/pictures/" + p.hash, "", (size_t)p.size + 4096, 30, &r, true);
        char err[200];
        if (o == GOT && r.status == 200) {
            if (puddle_media_store(ctx->storage, p.hash.c_str(), (const unsigned char *)r.body, r.body_len, (uint64_t)p.size,
                                   p.mime.c_str(), err, sizeof err) == 0)
                got = true;
            else
                puddle_log(PUDDLE_LOG_WARN, "pond %.12s…: picture %.12s… left out: %s", f->id.c_str(), p.hash.c_str(), err);
        }
        puddle_net_reply_free(&r);
        if (o == AWAY || o == CERT)
            break; /* the Pond is away: the next look tries again */
    }
    if (got)
        puddle_ponds_touch(ctx->ponds, f->id.c_str()); /* the app looks again, and finds them */
}

static void fetch_loop(puddle_ctx *ctx, Follower *f)
{
    while (true) {
        fetch_pictures(ctx, f);
        if (ctx->files)
            fetch_round(ctx, f);
        std::unique_lock<std::mutex> lk(f->mu);
        f->fetch_cv.wait_for(lk, std::chrono::seconds(FETCH_REST_S), [&] { return f->stopping || f->fetch_poked; });
        f->fetch_poked = false;
        if (f->stopping)
            break;
    }
}

static void poke_fetcher(Follower *f)
{
    std::lock_guard<std::mutex> g(f->mu);
    f->fetch_poked = true;
    f->fetch_cv.notify_all();
}

/* Try the addresses the Pond has told us of, other than the one in use (`better`: only those it puts before it), and use the
 * first where it answers, proven by its key. What answers there without that key is not the Pond, and nothing changes: so
 * neither a wrong address nor someone else's takes us from a Pond that can be reached. true if moved. */
static bool try_addresses(puddle_ctx *ctx, Follower *f, bool better)
{
    puddle_address to[PUDDLE_POND_ADDRESSES_MAX];
    const size_t n = puddle_ponds_other_addresses(ctx->ponds, f->id.c_str(), better ? 1 : 0, to);
    for (size_t i = 0; i < n; i++) {
        puddle_pond_conn conn;
        if (puddle_ponds_conn(ctx->ponds, f->id.c_str(), &conn) != 0)
            return false;
        {
            std::lock_guard<std::mutex> g(f->mu);
            if (f->stopping)
                return false;
        }
        conn.address = to[i];
        Call call;
        call.mu = &f->mu;
        call.sock = &f->sock;
        call.stopping = &f->stopping;
        puddle_net_reply r;
        member_call(ctx, conn, "GET", "/pond/v1/info", "", 1u << 20, 20, call, &r);
        const bool there = r.result == PUDDLE_NET_OK && r.status == 200;
        puddle_net_reply_free(&r);
        if (there && puddle_ponds_moved(ctx->ponds, f->id.c_str(), &to[i]) == 0) {
            puddle_log(PUDDLE_LOG_INFO, "pond %.12s… is at %s now", f->id.c_str(), to[i].address);
            return true;
        }
    }
    return false;
}

static void follow(puddle_ctx *ctx, Follower *f)
{
    const char *id = f->id.c_str();
    bool synced = false, reset = false;
    int backoff = 0;
    int64_t tried_ms = 0;        /* when the addresses the Pond puts first were last tried */
    std::string tried;           /* and which they were: new ones are tried at once */
    while (true) {
        {
            std::lock_guard<std::mutex> g(f->mu);
            if (f->stopping)
                break;
            f->poked = false;
        }
        say_what_waits(ctx, f);
        Outcome o = GOT;
        if (!synced) {
            o = sync_pond(ctx, f, reset);
            if (o == GOT) {
                synced = true, reset = false;
                poke_fetcher(f);
                check_my_pictures(ctx, f);
                say_what_waits(ctx, f);
            }
        }
        puddle_net_reply r;
        memset(&r, 0, sizeof r);
        if (o == GOT) {
            puddle_pond_conn conn;
            if (puddle_ponds_conn(ctx->ponds, id, &conn) != 0)
                break;
            puddle_ponds_set_status(ctx->ponds, id, "connected");
            {
                puddle_address first[PUDDLE_POND_ADDRESSES_MAX];
                const size_t n = puddle_ponds_other_addresses(ctx->ponds, id, 1, first);
                std::string now;
                for (size_t i = 0; i < n; i++)
                    now += std::string(first[i].address) + " ";
                if (n && (now != tried || puddle_mono_ms() - tried_ms >= MOVE_RETRY_MS)) {
                    try_addresses(ctx, f, true);
                    tried = now, tried_ms = puddle_mono_ms();
                }
            }
            o = follow_call(ctx, f, "GET", "/pond/v1/events?after=" + std::to_string(conn.cursor), "", EVENTS_MAX_BODY, 40, &r);
            if (o == GOT) {
                if (r.status == 200 && r.body)
                    puddle_pdm_events(ctx, id, r.body, r.body_len); /* direct messages, for us alone (docs/pond-dms.md) */
                int e = r.status == 200 ? puddle_ponds_events(ctx->ponds, id, r.body, r.body_len) : -1;
                if (e == 1)
                    synced = false, reset = true;
                else if (e == 0)
                    o = fill(ctx, f); /* a channel that is new has nothing held yet */
                else
                    o = AWAY;
                if (e == 0 && r.body_len > 40) /* not an empty answer: there may be files to fetch */
                    poke_fetcher(f);
            }
        }
        puddle_net_reply_free(&r);
        bool cut;
        {
            std::lock_guard<std::mutex> g(f->mu);
            cut = f->stopping || f->poked;
        }
        if (o == GOT || cut) {
            backoff = 0;
            continue;
        }
        if (o == GONE) {
            puddle_ponds_set_status(ctx->ponds, id, "removed");
            puddle_log(PUDDLE_LOG_INFO, "pond %.12s… no longer knows us; not following it", id);
            break;
        }
        if (try_addresses(ctx, f, false)) { /* not there (or something else is): somewhere else it told us of */
            synced = false, backoff = 0;
            continue;
        }
        /* once doubted, doubted until it proves itself: out of reach proves nothing */
        if (o == CERT) {
            puddle_pond_conn conn;
            puddle_pond_offer offer;
            Call call;
            call.mu = &f->mu;
            call.sock = &f->sock;
            call.stopping = &f->stopping;
            synced = false;
            const bool waiting = puddle_ponds_conn(ctx->ponds, id, &conn) == 0 && locked_offer(ctx, conn, call, &offer) == 0;
            puddle_ponds_set_status(ctx->ponds, id, waiting ? "locked" : "not_proven");
        }
        else if (!puddle_ponds_doubted(ctx->ponds, id))
            puddle_ponds_set_status(ctx->ponds, id, "unreachable");
        backoff = backoff ? std::min(backoff * 2, BACKOFF_MAX_S) : 2;
        if (!rest(f, o == CERT ? BACKOFF_MAX_S * 1000 : backoff * 1000LL))
            break;
    }
}

static void start_one(puddle_pond_followers *fs, const char *id)
{
    std::lock_guard<std::mutex> g(fs->mu);
    if (fs->all.count(id))
        return;
    auto f = std::make_unique<Follower>();
    f->id = id;
    Follower *raw = f.get();
    try {
        f->thread = std::thread(follow, fs->ctx, raw);
        f->fetch_thread = std::thread(fetch_loop, fs->ctx, raw);
    } catch (const std::system_error &) {
        puddle_log(PUDDLE_LOG_ERROR, "cannot start following pond %.12s…", id);
        return;
    }
    fs->all[id] = std::move(f);
}

static void stop_one(std::unique_ptr<Follower> &f)
{
    {
        std::lock_guard<std::mutex> g(f->mu);
        f->stopping = true;
        if (f->sock != PUDDLE_SOCK_NONE)
            puddle_sock_cut(f->sock);
        if (f->fetch_sock != PUDDLE_SOCK_NONE)
            puddle_sock_cut(f->fetch_sock);
        f->cv.notify_all();
        f->fetch_cv.notify_all();
    }
    if (f->thread.joinable())
        f->thread.join();
    if (f->fetch_thread.joinable())
        f->fetch_thread.join();
}

puddle_pond_followers *puddle_pond_followers_start(puddle_ctx *ctx)
{
    auto *fs = new puddle_pond_followers();
    fs->ctx = ctx;
    char(*ids)[PUDDLE_USER_ID_LEN + 1];
    size_t n;
    if (ctx->ponds && puddle_ponds_ids(ctx->ponds, &ids, &n) == 0) {
        for (size_t i = 0; i < n; i++)
            start_one(fs, ids[i]);
        free(ids);
    }
    return fs;
}

void puddle_pond_followers_stop(puddle_pond_followers *fs)
{
    if (!fs)
        return;
    std::map<std::string, std::unique_ptr<Follower>> all;
    {
        std::lock_guard<std::mutex> g(fs->mu);
        all.swap(fs->all);
    }
    for (auto &[id, f] : all)
        stop_one(f);
    delete fs;
}

static void stop_following(puddle_ctx *ctx, const char *id)
{
    if (!ctx->pond_followers)
        return;
    std::unique_ptr<Follower> f;
    {
        std::lock_guard<std::mutex> g(ctx->pond_followers->mu);
        auto it = ctx->pond_followers->all.find(id);
        if (it == ctx->pond_followers->all.end())
            return;
        f = std::move(it->second);
        ctx->pond_followers->all.erase(it);
    }
    stop_one(f);
}

/* Ask a Pond's follower to say something: `profile` or `keys`. */
static int ask_follower(puddle_ctx *ctx, const char *id, bool profile)
{
    if (!ctx->pond_followers)
        return -1;
    std::lock_guard<std::mutex> g(ctx->pond_followers->mu);
    auto it = ctx->pond_followers->all.find(id);
    if (it == ctx->pond_followers->all.end())
        return -1;
    Follower *f = it->second.get();
    {
        std::lock_guard<std::mutex> fg(f->mu);
        (profile ? f->send_profile : f->send_keys) = true;
    }
    poke(f);
    return 0;
}

/* ---------------------------------------------------------------- what the owner does */

/* `len` bytes as a malloc'd, NUL-terminated string (strndup, which Windows lacks); NULL if out of memory */
static char *copy_of(const char *p, size_t len)
{
    char *out = (char *)malloc(len + 1);
    if (out) {
        memcpy(out, p, len);
        out[len] = '\0';
    }
    return out;
}

int puddle_pond_join(puddle_ctx *ctx, const puddle_link *link, const char *profile_id, const char *answers, char out_id[PUDDLE_USER_ID_LEN + 1],
                     const char **code, char **detail)
{
    if (detail)
        *detail = NULL;
    if (!ctx->ponds || !link->invite[0]) {
        *code = "failed";
        return -1;
    }
    if (profile_id && (!ctx->profiles || !puddle_profiles_has(ctx->profiles, profile_id))) {
        *code = "no_profile";
        return -1;
    }
    std::string chain = chain_json(ctx), body(PUDDLE_PROFILE_JSON_MAX + chain.size() + 256, '\0');
    puddle_jw w;
    puddle_jw_init(&w, body.data(), body.size());
    puddle_jw_object(&w);
    puddle_jw_str(&w, "invite", link->invite);
    puddle_jw_key(&w, "chain");
    puddle_jw_raw(&w, chain.data(), chain.size());
    if (profile_id)
        write_profile(ctx, NULL, profile_id, &w);
    puddle_jw_end_object(&w);
    size_t n = puddle_jw_finish(&w);
    if (!n || chain.empty()) {
        *code = "failed";
        return -1;
    }
    if (!link->has_key) {
        *code = "bad_link"; /* an invite names the Pond by its sealing key; without it the join could be read on the way */
        return -1;
    }
    puddle_net_reply r;
    /* an entry form answered (the Pond's docs/design.md, "Entry form"): the application goes first, then the join says where it is */
    if (answers) {
        std::string apply = body.substr(0, n - 1) + ",\"answers\":" + answers + "}";
        Call ac;
        ac.seal_key = link->key;
        pond_call(ctx, &link->address, PUDDLE_RECIPIENT_ANY, "POST", "/pond/v1/apply", apply, 1u << 20, 30, &ac, &r);
        const int st = r.status;
        if (r.result == PUDDLE_NET_OK && (st == 400 || (st == 409 && r.body && !strstr(r.body, "application_pending")))) {
            *code = st == 400 ? "bad_answers" : "application_refused";
            if (detail && r.body)
                *detail = copy_of(r.body, r.body_len);
            puddle_net_reply_free(&r);
            return -1;
        }
        puddle_net_reply_free(&r);
    }
    Call call; /* first contact: sealed to the key the invite gave; its signing key comes in the answer */
    call.seal_key = link->key;
    pond_call(ctx, &link->address, PUDDLE_RECIPIENT_ANY, "POST", "/pond/v1/join", body.substr(0, n), 1u << 20, 30, &call, &r);
    if (r.result == PUDDLE_NET_OK && r.status == 409 && r.body) { /* it asks for an application, or has one */
        for (const char *c : {"application_required", "application_pending", "application_declined"})
            if (std::string_view(r.body, r.body_len).find(c) != std::string_view::npos) {
                *code = c;
                if (detail)
                    *detail = copy_of(r.body, r.body_len);
                puddle_net_reply_free(&r);
                return -1;
            }
    }
    int rc = -1;
    if (r.result != PUDDLE_NET_OK || (r.status != 200 && r.status != 404))
        puddle_log(PUDDLE_LOG_WARN, "joining the pond at %s: %s%s(HTTP %d)", link->address.address, r.reason, r.reason[0] ? " " : "",
                   r.status);
    if (r.result == PUDDLE_NET_OFFLINE)
        *code = "unreachable";
    else if (r.result != PUDDLE_NET_OK || (r.status != 200 && r.status != 404))
        *code = "not_a_pond";
    else if (r.status == 404)
        *code = "invite_refused";
    else if (puddle_ponds_add(ctx->ponds, &link->address, link->key, r.body, r.body_len, out_id) != 0)
        *code = "not_a_pond";
    else
        rc = 0;
    puddle_net_reply_free(&r);
    if (rc != 0)
        return rc;
    char place[PUDDLE_PLACE_MAX], err[160];
    if (ctx->assignments && puddle_place_pond(out_id, place) == 0)
        puddle_assignments_set(ctx->assignments, place, profile_id, err, sizeof err);
    puddle_log(PUDDLE_LOG_INFO, "joined pond %.12s… at %s", out_id, link->address.address);
    if (ctx->pond_followers)
        start_one(ctx->pond_followers, out_id);
    /* a member can send pictures only once it is one: the profile goes again, with them (docs/ponds.md, "Pictures") */
    if (profile_id && puddle_ponds_has_feature(ctx->ponds, out_id, "pictures"))
        ask_follower(ctx, out_id, true);
    return 0;
}

/* A call the owner is waiting on. */
static bool owner_call(puddle_ctx *ctx, const char *pond, const char *method, const std::string &target, const std::string &body,
                       size_t max_body, puddle_net_reply *r, const char **code, int total_s = 20)
{
    puddle_pond_conn conn;
    memset(r, 0, sizeof *r);
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, &conn) != 0) {
        *code = "no_pond";
        return false;
    }
    if (puddle_ponds_doubted(ctx->ponds, pond)) { /* first whether it is the Pond again, with nothing of the owner's (pond#59) */
        Call ask;
        member_call(ctx, conn, "GET", "/pond/v1/info", "", 1u << 20, 20, ask, r);
        if (refused(r))
            return true;
        if (r->result != PUDDLE_NET_OK) {
            *code = r->result == PUDDLE_NET_OFFLINE ? "unreachable"
                    : r->result != PUDDLE_NET_NOT_PROVEN ? "failed"
                    : puddle_ponds_locked(ctx->ponds, pond) ? "locked" : "not_proven";
            return false;
        }
        puddle_net_reply_free(r);
        memset(r, 0, sizeof *r);
        puddle_ponds_set_status(ctx->ponds, pond, "connecting");
        if (puddle_ponds_conn(ctx->ponds, pond, &conn) != 0) {
            *code = "no_pond";
            return false;
        }
    }
    Call call;
    member_call(ctx, conn, method, target, body, max_body, total_s, call, r);
    if (r->result == PUDDLE_NET_OK || refused(r))
        return true;
    *code = r->result == PUDDLE_NET_OFFLINE                                                            ? "unreachable"
            : r->result == PUDDLE_NET_NOT_PROVEN                                                       ? "not_proven"
                                                                                                       : "failed";
    return false;
}

bool puddle_pond_call(puddle_ctx *ctx, const char *pond, const char *method, const std::string &target, const std::string &body,
                      size_t max_body, int total_s, int *status, std::string *reply, const char **code)
{
    puddle_net_reply r;
    bool ok = owner_call(ctx, pond, method, target, body, max_body, &r, code, total_s);
    if (ok && refused(&r)) {
        *code = "removed";
        ok = false;
    }
    if (ok) {
        *status = r.status;
        reply->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
    }
    puddle_net_reply_free(&r);
    return ok;
}

/* Make sure the Pond has file `ref` whole: begin it there with its chunk hashes, and send each chunk it is missing. */
static bool upload_file(puddle_ctx *ctx, const char *pond, const puddle_file_ref &ref, const char **code)
{
    int64_t size;
    unsigned char *hashes;
    uint32_t count;
    if (!ctx->files || puddle_files_state(ctx->files, ref.id, nullptr, nullptr) != PUDDLE_FILE_WHOLE ||
        puddle_files_chunk_list(ctx->files, ref.id, &size, &hashes, &count) != 0) {
        *code = "no_file";
        return false;
    }
    int64_t max = puddle_ponds_files_max(ctx->ponds, pond);
    if (max <= 0 || size > max) {
        free(hashes);
        *code = max <= 0 ? "files_off" : "too_large";
        return false;
    }
    std::string b64(((size_t)count * 32 + 2) / 3 * 4 + 4, '\0');
    b64.resize(puddle_base64_encode(hashes, (size_t)count * 32, b64.data(), b64.size()));
    free(hashes);
    std::string F = std::string("/pond/v1/files/") + ref.id;
    puddle_net_reply r;
    if (!owner_call(ctx, pond, "POST", F, "{\"size\":" + std::to_string(size) + ",\"chunks\":\"" + b64 + "\"}", 1u << 20, &r, code))
        return puddle_net_reply_free(&r), false;
    std::vector<int64_t> missing;
    puddle_span all = {r.body, r.body_len}, arr, item;
    size_t cur = 0;
    bool ok = r.status == 200 && r.body && puddle_json_member(all.p, all.len, "missing", &arr) == 0;
    while (ok && puddle_json_array_next(arr, &cur, &item) == 1) {
        int64_t n;
        if (puddle_json_int64(item, &n) == 0 && n >= 0 && n < count)
            missing.push_back(n);
    }
    if (!ok)
        *code = refused(&r) ? "removed" : pond_error(&r, "failed");
    puddle_net_reply_free(&r);
    for (size_t i = 0; ok && i < missing.size(); i++) {
        unsigned char *data;
        size_t len;
        if (puddle_files_read_chunk(ctx->files, ref.id, (uint32_t)missing[i], &data, &len) != 0) {
            *code = "no_file";
            return false;
        }
        std::string bytes((const char *)data, len);
        free(data);
        for (int attempt = 0; attempt < 5; attempt++) {
            if (!owner_call(ctx, pond, "POST", F + "/chunks/" + std::to_string(missing[i]), bytes, 4096, &r, code, 120))
                return puddle_net_reply_free(&r), false;
            int status = r.status;
            if (status != 204 && status != 429)
                *code = refused(&r) ? "removed" : pond_error(&r, "failed");
            puddle_net_reply_free(&r);
            if (status == 204)
                break;
            if (status != 429 || attempt == 4)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(500)); /* the Pond asks us to slow down */
        }
    }
    return ok;
}

int puddle_pond_send(puddle_ctx *ctx, const char *pond, int64_t channel, const char *text, const char *files, size_t files_len,
                     int64_t reply_to, const char **code)
{
    if (!ctx->ponds || !puddle_ponds_has_channel(ctx->ponds, pond, channel)) {
        *code = ctx->ponds && puddle_ponds_conn(ctx->ponds, pond, NULL) == 0 ? "no_channel" : "no_pond";
        return -1;
    }
    puddle_file_ref *refs = nullptr;
    size_t nrefs = 0;
    if (files && files_len && puddle_file_refs_parse(files, files_len, &refs, &nrefs) != 0) {
        *code = "no_file";
        return -1;
    }
    for (size_t i = 0; i < nrefs; i++) {
        if (!upload_file(ctx, pond, refs[i], code)) {
            free(refs);
            return -1;
        }
        if (refs[i].thumb[0]) { /* protocol 17: the picture goes without one that will not go */
            puddle_file_ref t{};
            memcpy(t.id, refs[i].thumb, sizeof t.id);
            const char *why = "failed";
            if (!upload_file(ctx, pond, t, &why))
                refs[i].thumb[0] = 0;
        }
    }
    unsigned char rnd[12];
    char nonce[25];
    RAND_bytes(rnd, sizeof rnd);
    puddle_hex_encode(rnd, sizeof rnd, nonce);
    size_t tl = strlen(text);
    std::string body(tl * 6 + nrefs * 4096 + 128, '\0');
    puddle_jw w;
    puddle_jw_init(&w, body.data(), body.size());
    puddle_jw_object(&w);
    puddle_jw_str(&w, "text", text);
    puddle_jw_str(&w, "nonce", nonce);
    if (reply_to > 0) /* protocol 15: the message it answers */
        puddle_jw_num(&w, "reply_to", reply_to);
    if (nrefs) {
        puddle_jw_key(&w, "files");
        puddle_file_refs_write(&w, refs, nrefs);
    }
    puddle_jw_end_object(&w);
    free(refs);
    size_t n = puddle_jw_finish(&w);
    puddle_net_reply r;
    std::string target = "/pond/v1/channels/" + std::to_string(channel) + "/send";
    int rc = -1;
    /* the nonce makes a second try safe: if the first was posted and only its answer lost, the Pond posts nothing new */
    for (int attempt = 0; attempt < 2 && rc != 0; attempt++) {
        if (attempt)
            puddle_net_reply_free(&r);
        if (!owner_call(ctx, pond, "POST", target, body.substr(0, n), 1u << 16, &r, code))
            continue;
        if (r.status == 200 && puddle_ponds_sent(ctx->ponds, pond, r.body, r.body_len) == 0)
            rc = 0;
        else
            *code = refused(&r) ? "removed" : pond_error(&r, "failed");
        break;
    }
    puddle_net_reply_free(&r);
    if (rc == 0 && nrefs)
        if (Follower *f = nullptr; ctx->pond_followers) {
            std::lock_guard<std::mutex> g(ctx->pond_followers->mu);
            auto it = ctx->pond_followers->all.find(pond);
            if (it != ctx->pond_followers->all.end() && (f = it->second.get()))
                poke_fetcher(f); /* hold what we sent for this message, as for any other */
        }
    return rc;
}

int puddle_pond_history(puddle_ctx *ctx, const char *pond, int64_t channel, int64_t before, int limit, char **page, size_t *len,
                        const char **code)
{
    puddle_net_reply r;
    std::string target = "/pond/v1/channels/" + std::to_string(channel) + "/messages?limit=" + std::to_string(limit);
    if (before > 0)
        target += "&before=" + std::to_string(before);
    if (!owner_call(ctx, pond, "GET", target, "", 4u << 20, &r, code)) {
        puddle_net_reply_free(&r);
        return -1;
    }
    int rc = -1;
    if (r.status != 200 || !r.body)
        *code = refused(&r) ? "removed" : pond_error(&r, "failed");
    else if (!(*page = (char *)malloc(r.body_len + 1)))
        *code = "failed";
    else {
        memcpy(*page, r.body, r.body_len);
        (*page)[r.body_len] = '\0';
        *len = r.body_len;
        puddle_ponds_history(ctx->ponds, pond, channel, before, r.body, r.body_len, limit); /* kept, if it joins onto what is */
        rc = 0;
    }
    puddle_net_reply_free(&r);
    return rc;
}

int puddle_pond_fetch(puddle_ctx *ctx, const char *pond, int64_t channel, int64_t message, const char *file, const char **code)
{
    if (!ctx->ponds || !puddle_ponds_has_channel(ctx->ponds, pond, channel)) {
        *code = ctx->ponds && puddle_ponds_conn(ctx->ponds, pond, NULL) == 0 ? "no_channel" : "no_pond";
        return -1;
    }
    if (!puddle_file_id_valid(file) || !ctx->pond_followers) {
        *code = "failed";
        return -1;
    }
    std::lock_guard<std::mutex> g(ctx->pond_followers->mu);
    auto it = ctx->pond_followers->all.find(pond);
    if (it == ctx->pond_followers->all.end()) {
        *code = "removed"; /* not followed: it no longer has us */
        return -1;
    }
    Follower *f = it->second.get();
    {
        std::lock_guard<std::mutex> fg(f->mu);
        f->asked.push_back(std::string(file) + " " + std::to_string(channel) + " " + std::to_string(message));
    }
    poke_fetcher(f);
    return 0;
}

int puddle_pond_page_fetch(puddle_ctx *ctx, const char *pond, int64_t page, const char *file, int64_t size, const char **code)
{
    if (!puddle_file_id_valid(file) || !ctx->pond_followers || page <= 0 || size <= 0) {
        *code = "failed";
        return -1;
    }
    std::lock_guard<std::mutex> g(ctx->pond_followers->mu);
    auto it = ctx->pond_followers->all.find(pond);
    if (it == ctx->pond_followers->all.end()) {
        *code = "no_pond";
        return -1;
    }
    Follower *f = it->second.get();
    {
        std::lock_guard<std::mutex> fg(f->mu);
        f->asked.push_back(std::string(file) + " 0 " + std::to_string(page) + " " + std::to_string(size));
    }
    poke_fetcher(f);
    return 0;
}

int puddle_pond_upload(puddle_ctx *ctx, const char *pond, const char *files, size_t files_len, const char **code)
{
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, NULL) != 0) {
        *code = "no_pond";
        return -1;
    }
    puddle_file_ref *refs = nullptr;
    size_t nrefs = 0;
    if (files && files_len && puddle_file_refs_parse(files, files_len, &refs, &nrefs) != 0) {
        *code = "no_file";
        return -1;
    }
    for (size_t i = 0; i < nrefs; i++) {
        int64_t size = 0;
        if (!ctx->files || puddle_files_state(ctx->files, refs[i].id, &size, nullptr) != PUDDLE_FILE_WHOLE)
            continue; /* not here: the Pond has it already, or says no_file */
        if (!upload_file(ctx, pond, refs[i], code)) {
            free(refs);
            return -1;
        }
    }
    free(refs);
    return 0;
}

int puddle_pond_admin(puddle_ctx *ctx, const char *pond, const char *method, const char *target, const char *body, size_t len,
                      int *status, char **reply, size_t *reply_len, const char **code)
{
    if (strncmp(target, "/pond/v1/admin/", 15) != 0 && strcmp(target, "/pond/v1/roles/answer") != 0 && strcmp(target, "/pond/v1/pictures") != 0 &&
        strncmp(target, "/pond/v1/pages/", 15) != 0 && strcmp(target, "/pond/v1/role_color") != 0 && strcmp(target, "/pond/v1/orders") != 0 && strcmp(target, "/pond/v1/unlock") != 0 &&
        strncmp(target, "/pond/v1/voice/members/", 23) != 0 && strncmp(target, "/pond/v1/channels/", 18) != 0) {
        *code = "failed";
        return -1;
    }
    puddle_net_reply r;
    if (!owner_call(ctx, pond, method, target, body ? std::string(body, len) : std::string(), 4u << 20, &r, code)) {
        puddle_net_reply_free(&r);
        return -1;
    }
    *status = r.status;
    *reply = (char *)malloc(r.body_len + 1);
    if (!*reply) {
        puddle_net_reply_free(&r);
        *code = "failed";
        return -1;
    }
    if (r.body_len)
        memcpy(*reply, r.body, r.body_len);
    (*reply)[r.body_len] = '\0';
    *reply_len = r.body_len;
    puddle_net_reply_free(&r);
    return 0;
}

int puddle_pond_voice_call(puddle_ctx *ctx, const char *pond, const char *target, const char *body, size_t len, int *status, char **reply,
                           size_t *reply_len, const char **code)
{
    static const char join_tail[] = "/voice/join";
    size_t tl = strlen(target), jl = sizeof join_tail - 1;
    bool joining = strncmp(target, "/pond/v1/channels/", 18) == 0 && tl > jl && strcmp(target + tl - jl, join_tail) == 0;
    if (!joining && strncmp(target, "/pond/v1/voice/", 15) != 0) {
        *code = "failed";
        return -1;
    }
    puddle_net_reply r;
    if (!owner_call(ctx, pond, "POST", target, body ? std::string(body, len) : std::string(), 1u << 16, &r, code)) {
        puddle_net_reply_free(&r);
        return -1;
    }
    *status = r.status;
    if (refused(&r)) { /* the Pond doesn't know us at all (a voice session it dropped is a 404 no_session, passed on) */
        puddle_net_reply_free(&r);
        *code = "removed";
        return -1;
    }
    *reply = (char *)malloc(r.body_len + 1);
    if (!*reply) {
        puddle_net_reply_free(&r);
        *code = "failed";
        return -1;
    }
    if (r.body_len)
        memcpy(*reply, r.body, r.body_len);
    (*reply)[r.body_len] = '\0';
    *reply_len = r.body_len;
    puddle_net_reply_free(&r);
    return 0;
}

static void poke_one(puddle_ctx *ctx, const char *pond)
{
    if (!ctx->pond_followers)
        return;
    std::lock_guard<std::mutex> g(ctx->pond_followers->mu);
    auto it = ctx->pond_followers->all.find(pond);
    if (it != ctx->pond_followers->all.end())
        poke(it->second.get());
}

int puddle_pond_trust(puddle_ctx *ctx, const char *pond, const char *check_code, const char **code)
{
    puddle_pond_conn conn;
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, &conn) != 0) {
        *code = "no_pond";
        return -1;
    }
    if (!puddle_ponds_doubted(ctx->ponds, pond)) {
        *code = "not_needed"; /* never a way to be talked out of a key that works */
        return -1;
    }
    std::string t;
    for (const char *s = check_code; *s; s++)
        if (!isspace((unsigned char)*s))
            t += (char)tolower((unsigned char)*s);
    unsigned char seal[32];
    if (t.size() != 2 * PUDDLE_USER_ID_LEN + 1 || t[PUDDLE_USER_ID_LEN] != '-' || !puddle_id_valid(t.substr(0, PUDDLE_USER_ID_LEN).c_str()) ||
        puddle_base32_decode(t.c_str() + PUDDLE_USER_ID_LEN + 1, seal, 32) != 0) {
        *code = "bad_code";
        return -1;
    }
    if (t.compare(0, PUDDLE_USER_ID_LEN, pond) != 0) {
        *code = "other_pond";
        return -1;
    }
    /* whoever answers this, sealed, has the key the operator named; its signing key comes in the answer, as when joining */
    Call call;
    call.seal_key = seal;
    puddle_net_reply r;
    pond_call(ctx, &conn.address, conn.id, "GET", "/pond/v1/info", "", 1u << 20, 20, &call, &r);
    int rc = -1;
    if (r.result == PUDDLE_NET_OFFLINE)
        *code = "unreachable";
    else if (r.result != PUDDLE_NET_OK || !r.opened || r.status != 200 || puddle_ponds_trust(ctx->ponds, pond, seal, r.body, r.body_len) != 0)
        *code = "code_refused";
    else
        rc = 0;
    puddle_net_reply_free(&r);
    if (rc == 0)
        poke_one(ctx, pond);
    return rc;
}

int puddle_pond_unlock_setup(puddle_ctx *ctx, const char *pond, const char **code)
{
    unsigned char key[32];
    char hex[65];
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, NULL) != 0) {
        *code = "no_pond";
        return -1;
    }
    if (!puddle_ponds_has_feature(ctx->ponds, pond, "unlock")) {
        *code = "not_allowed";
        return -1;
    }
    if (RAND_bytes(key, 32) != 1) {
        *code = "internal";
        return -1;
    }
    puddle_hex_encode(key, 32, hex);
    std::string body = std::string("{\"key\":\"") + hex + "\"}";
    puddle_net_reply r;
    int rc = -1;
    if (owner_call(ctx, pond, "POST", "/pond/v1/unlock", body, 4096, &r, code)) {
        if (refused(&r))
            *code = "removed";
        else if (r.status == 409)
            *code = "not_allowed";
        else if (r.status != 204)
            *code = "failed";
        else if (puddle_ponds_set_unlock_key(ctx->ponds, pond, key) != 0)
            *code = "internal";
        else
            rc = 0;
    }
    puddle_net_reply_free(&r);
    OPENSSL_cleanse(key, sizeof key);
    OPENSSL_cleanse(hex, sizeof hex);
    OPENSSL_cleanse(&body[0], body.size());
    return rc;
}

int puddle_pond_unlock(puddle_ctx *ctx, const char *pond, const char **code)
{
    puddle_pond_conn conn;
    puddle_pond_offer offer;
    unsigned char key[32], enc[PP_SEAL_ENC_LEN], ct[32 + PP_SEAL_TAG_LEN];
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, &conn) != 0) {
        *code = "no_pond";
        return -1;
    }
    Call ask;
    if (locked_offer(ctx, conn, ask, &offer) != 0) {
        *code = "not_locked";
        poke_one(ctx, pond);
        return -1;
    }
    if (puddle_ponds_unlock_key(ctx->ponds, pond, offer.kid, key) != 0) {
        *code = "no_key";
        return -1;
    }
    int rc = -1;
    if (pp_unlock_seal(offer.key, offer.kid, "puddle", key, NULL, enc, ct) != 0) {
        *code = "internal";
    } else {
        char eh[2 * PP_SEAL_ENC_LEN + 1], ch[2 * sizeof ct + 1];
        puddle_hex_encode(enc, sizeof enc, eh);
        puddle_hex_encode(ct, sizeof ct, ch);
        const std::string body = std::string("{\"kind\":\"puddle\",\"enc\":\"") + eh + "\",\"sealed\":\"" + ch + "\"}";
        puddle_net_opts o;
        memset(&o, 0, sizeof o);
        o.unsigned_request = 1;
        puddle_net_reply r;
        puddle_net_request(&conn.address, "POST", (std::string("/unlock/v1?id=") + pond).c_str(), body.data(), body.size(), ctx->identity, pond, &o, &r);
        if (r.result == PUDDLE_NET_OK && r.status == 204)
            rc = 0;
        else
            *code = r.result == PUDDLE_NET_OFFLINE ? "unreachable" : "unlock_refused";
        puddle_net_reply_free(&r);
    }
    OPENSSL_cleanse(key, sizeof key);
    if (rc == 0)
        poke_one(ctx, pond);
    return rc;
}

static void forget_pond(puddle_ctx *ctx, const char *pond)
{
    stop_following(ctx, pond);
    if (ctx->files && ctx->config)
        for (auto &[k, h] : read_held(ctx, pond))
            let_go(ctx, pond, h);
}

void puddle_pond_drop(puddle_ctx *ctx, const char *pond)
{
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, NULL) != 0)
        return;
    forget_pond(ctx, pond);
    puddle_ponds_remove(ctx->ponds, pond);
}

int puddle_pond_adopt(puddle_ctx *ctx, const char *pond, const char *record, size_t len)
{
    puddle_span v;
    const auto text = [&](const char *name, size_t cap) {
        std::vector<char> out(cap);
        if (puddle_json_member(record, len, name, &v) != 0 || puddle_json_string(v, out.data(), cap) != 0)
            return std::string();
        return std::string(out.data());
    };
    const std::string address = text("address", PUDDLE_ADDR_MAX), key = text("key", 65), seal = text("seal_key", 65),
                      unlock = text("unlock", 65), kid = text("unlock_kid", 33);
    if (!ctx->ponds)
        return -1;
    if (puddle_ponds_conn(ctx->ponds, pond, NULL) != 0) {
        puddle_pond_conn conn;
        memset(&conn, 0, sizeof conn);
        snprintf(conn.id, sizeof conn.id, "%s", pond);
        if (puddle_address_parse(address.c_str(), &conn.address) != 0 || key.size() != 64 || seal.size() != 64 ||
            puddle_hex_decode(key.c_str(), conn.key, 32) != 0 || puddle_hex_decode(seal.c_str(), conn.seal_key, 32) != 0)
            return -1;
        Call call;
        puddle_net_reply r;
        member_call(ctx, conn, "GET", "/pond/v1/info", "", 1u << 20, 20, call, &r);
        char id[PUDDLE_USER_ID_LEN + 1] = "";
        const bool ok = r.result == PUDDLE_NET_OK && r.status == 200 &&
                        puddle_ponds_add(ctx->ponds, &conn.address, conn.seal_key, r.body, r.body_len, id) == 0;
        puddle_net_reply_free(&r);
        if (!ok || strcmp(id, pond) != 0)
            return -1;
        puddle_log(PUDDLE_LOG_INFO, "pond %.12s…: one of your devices is in it, so this one is too", pond);
    }
    puddle_ponds_adopt_unlock(ctx->ponds, pond, unlock.c_str(), kid.c_str());
    if (ctx->pond_followers)
        start_one(ctx->pond_followers, pond);
    return 0;
}

int puddle_pond_leave(puddle_ctx *ctx, const char *pond, const char **code)
{
    if (!ctx->ponds || puddle_ponds_conn(ctx->ponds, pond, NULL) != 0) {
        *code = "no_pond";
        return -1;
    }
    forget_pond(ctx, pond);
    puddle_net_reply r;
    const char *ignored;
    if (owner_call(ctx, pond, "POST", "/pond/v1/leave", "", 4096, &r, &ignored) && r.status != 204)
        puddle_log(PUDDLE_LOG_INFO, "pond %.12s… answered %d to leaving; forgetting it anyway", pond, r.status);
    puddle_net_reply_free(&r);
    puddle_ponds_remove(ctx->ponds, pond);
    char place[PUDDLE_PLACE_MAX], err[160];
    if (ctx->assignments && puddle_place_pond(pond, place) == 0)
        puddle_assignments_set(ctx->assignments, place, NULL, err, sizeof err);
    return 0;
}

int puddle_pond_profile_push(puddle_ctx *ctx, const char *pond)
{
    return ask_follower(ctx, pond, true);
}

void puddle_ponds_keys_rolled(puddle_ctx *ctx)
{
    char(*ids)[PUDDLE_USER_ID_LEN + 1];
    size_t n;
    if (!ctx->ponds || puddle_ponds_ids(ctx->ponds, &ids, &n) != 0)
        return;
    for (size_t i = 0; i < n; i++)
        ask_follower(ctx, ids[i], false);
    free(ids);
}
