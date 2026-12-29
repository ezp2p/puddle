#include "federation/pools.h"

#include "base/json.h"
#include "base/seal.h"
#include "core/account.h"
#include "http/client.h"
#include "pool/joining.hpp"
#include "pool/peer.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

using puddle::pool::Key;
using puddle::pool::Peer;

namespace {

/* a signed, sealed request, whose answer must carry their receipt */
struct Net : puddle::pool::Transport {
    puddle_ctx *ctx;
    explicit Net(puddle_ctx *c) : ctx(c) {}
    int call(const puddle::pool::Remote &to, const std::string &method, const std::string &target, const std::string &body,
             std::string *reply) override
    {
        puddle_address addr;
        if (puddle_address_parse(to.address.c_str(), &addr) != 0)
            return 0;
        puddle_net_opts o = {};
        o.peer_pub = to.sign.data();
        o.seal_pub = to.seal.data();
        o.max_body = 1024 * 1024;
        puddle_net_reply r = {};
        puddle_net_request(&addr, method.c_str(), target.c_str(), body.empty() ? NULL : body.data(), body.size(), ctx->identity,
                           to.id.c_str(), &o, &r);
        int status = r.result == PUDDLE_NET_OK ? r.status : 0;
        reply->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        puddle_net_reply_free(&r);
        return status;
    }
};

struct Pools {
    ~Pools() { puddle_bucket_free(join_bucket); }
    Net net;
    std::unique_ptr<Peer> peer;
    Key key{};
    puddle::pool::JoinServer joins;
    puddle_bucket *join_bucket = puddle_bucket_new(0.1, 10); /* each attempt is a guess: few of them */
    explicit Pools(puddle_ctx *ctx) : net(ctx) {}
};

struct Worker {
    std::thread thread;
    std::mutex mu;
    std::condition_variable wake;
    bool stop = false;
};

Peer *peer_of(puddle_ctx *ctx)
{
    return (Peer *)ctx->pools;
}

/* ctx->pools is the Peer; the rest of what belongs to it is found from here */
std::mutex g_mu;
std::map<puddle_ctx *, std::unique_ptr<Pools>> g_pools;

int pool_key(void *user, const char *sender, const char *kid, unsigned char pub[32])
{
    puddle_ctx *ctx = (puddle_ctx *)user;
    Key k;
    if (!ctx->pools || !peer_of(ctx)->knows(sender, kid, &k))
        return 0;
    memcpy(pub, k.data(), 32);
    return 1;
}

/* a join proves itself: the chain in the body is the sender's, and names the key the request is signed with */
int join_key(puddle_ctx *ctx, const unsigned char *body, size_t len, const char *sender, const char *kid, unsigned char pub[32])
{
    std::string chain;
    std::vector<Key> keys;
    Key enc;
    uint64_t seq;
    char have[65];
    if (ctx->anon_bucket && !puddle_bucket_take(ctx->anon_bucket, puddle_ctx_now_ms(ctx))) /* strangers can ask: checking costs */
        return 0;
    if (!puddle::pool::json_get(std::string((const char *)body, len), "chain", &chain) ||
        !puddle::pool::chain_keys(chain, sender, &keys, &enc, &seq))
        return 0;
    pp_key_id(keys.back().data(), have);
    if (strcmp(have, kid) != 0)
        return 0;
    memcpy(pub, keys.back().data(), 32);
    return 1;
}

/* the passphrases and codes that can let someone in now: of Pools we administer and share */
puddle::pool::JoinServer::Records join_records(puddle_ctx *ctx)
{
    struct All {
        Peer *peer;
        puddle::pool::JoinServer::Records out;
    } all{ peer_of(ctx), {} };
    puddle_account *a = puddle_account_of(ctx->storage);
    if (!a)
        return {};
    puddle_account_each(
        a, "join",
        [](void *user, const char *key, const char *json, size_t len) {
            All *all = (All *)user;
            puddle::pool::JoinRecord r;
            if (puddle::pool::parse_join_record(std::string(json, len), &r) && all->peer->may_invite(r.pool))
                all->out.push_back({ key, r });
            return 0;
        },
        &all);
    return all.out;
}

/* POST /join/v1/{start,finish}: anyone may ask; with nothing to offer it is a route that isn't there (pool/joining.hpp) */
int join_serve(const puddle_call *call, puddle_jw *)
{
    puddle_ctx *ctx = call->ctx;
    Pools *p;
    {
        std::lock_guard<std::mutex> hold(g_mu);
        auto it = g_pools.find(ctx);
        if (it == g_pools.end())
            return 404;
        p = it->second.get();
    }
    std::string body((const char *)call->body, call->body_len), reply;
    int64_t now = puddle_ctx_now_ms(ctx);
    if (!strcmp(call->req->path, "/join/v1/start")) {
        puddle::pool::JoinServer::Records records = join_records(ctx);
        if (records.empty() || !puddle_bucket_take(p->join_bucket, now))
            return 404;
        reply = p->joins.start(body, records, now);
    } else {
        reply = p->joins.finish(body, now, [ctx](const std::string &id, const puddle::pool::JoinRecord &r) {
            /* for one person, today */
            std::string link = peer_of(ctx)->invite(r.pool, 24LL * 3600 * 1000, 1);
            if (!link.empty() && r.once)
                puddle_account_remove(puddle_account_of(ctx->storage), "join", id.c_str());
            return link;
        });
    }
    if (reply.empty())
        return 404;
    unsigned char *data = (unsigned char *)malloc(reply.size());
    if (!data)
        return 500;
    memcpy(data, reply.data(), reply.size());
    call->blob->data = data;
    call->blob->len = reply.size();
    snprintf(call->blob->mime, sizeof call->blob->mime, "application/json");
    return 200;
}

int serve(const puddle_call *call, puddle_jw *)
{
    static const char prefix[] = "/pool/v1/";
    if (!call->ctx->pools || !call->sender)
        return 404;
    puddle::pool::Answer a = peer_of(call->ctx)->handle(call->sender, call->req->method, call->req->path + sizeof prefix - 1,
                                                        std::string((const char *)call->body, call->body_len));
    if (a.status != 200)
        return a.status;
    /* a page of events is bigger than a handler's buffer: sent as a blob */
    unsigned char *data = (unsigned char *)malloc(a.body.size());
    if (!data)
        return 500;
    memcpy(data, a.body.data(), a.body.size());
    call->blob->data = data;
    call->blob->len = a.body.size();
    snprintf(call->blob->mime, sizeof call->blob->mime, "%s", a.binary ? "application/octet-stream" : "application/json");
    return 200;
}

void run(puddle_ctx *ctx, Worker *w)
{
    Pools *p;
    {
        std::lock_guard<std::mutex> hold(g_mu);
        p = g_pools[ctx].get();
    }
    for (;;) {
        {
            std::unique_lock<std::mutex> hold(w->mu);
            w->wake.wait_for(hold, std::chrono::milliseconds(500), [w] { return w->stop; });
            if (w->stop)
                return;
        }
        Key now;
        puddle_identity_public(ctx->identity, now.data(), NULL, NULL);
        if (now != p->key) {
            p->key = now;
            p->peer->rolled(now);
        }
        p->peer->tick();
    }
}

} // namespace

extern "C" const puddle_route puddle_pool_routes[] = {
    { "POST", "/join/v1/start", PUDDLE_AUTH_ANYONE, 4096, join_serve, NULL },
    { "POST", "/join/v1/finish", PUDDLE_AUTH_ANYONE, 4096, join_serve, NULL },
    { "POST", "/pool/v1/{pool:id}/join", PUDDLE_AUTH_POOL_JOIN, 128 * 1024, serve, join_key },
    { "GET", "/pool/v1/{pool:id}/summary", PUDDLE_AUTH_POOL, 0, serve, NULL },
    { "GET", "/pool/v1/{pool:id}/logs/{log:id}", PUDDLE_AUTH_POOL, 0, serve, NULL },
    { "POST", "/pool/v1/{pool:id}/events/pull", PUDDLE_AUTH_POOL, 64 * 1024, serve, NULL },
    { "POST", "/pool/v1/{pool:id}/events/push", PUDDLE_AUTH_POOL, 256 * 1024, serve, NULL },
    { "GET", "/pool/v1/{pool:id}/files/{blob:event}", PUDDLE_AUTH_POOL, 0, serve, NULL },
    { "GET", "/pool/v1/{pool:id}/files/{blob:event}/{n:index}", PUDDLE_AUTH_POOL, 0, serve, NULL },
    { "POST", "/pool/v1/{pool:id}/files/{blob:event}", PUDDLE_AUTH_POOL, 640 * 1024, serve, NULL },
    { "POST", "/pool/v1/{pool:id}/files/{blob:event}/{n:index}", PUDDLE_AUTH_POOL, 384 * 1024, serve, NULL },
};
extern "C" const size_t puddle_pool_routes_count = sizeof puddle_pool_routes / sizeof puddle_pool_routes[0];

extern "C" char *puddle_pools_callers(puddle_ctx *ctx)
{
    if (!ctx->pools)
        return NULL;
    std::string out;
    for (const auto &[id, chain] : peer_of(ctx)->callers()) {
        std::string quoted(chain.size() * 2 + 8, '\0'); /* the chain is JSON text, carried as a string */
        puddle_jw w;
        puddle_jw_init(&w, quoted.data(), quoted.size());
        puddle_jw_string_n(&w, chain.data(), chain.size());
        size_t n = puddle_jw_finish(&w);
        if (!n)
            continue;
        out += (out.empty() ? "{\"id\":\"" : ",{\"id\":\"") + id + "\",\"chain\":";
        out.append(quoted.data(), n);
        out += "}";
    }
    for (const auto &[id, key] : peer_of(ctx)->node_callers()) /* seed nodes, which have no chain */
        out += (out.empty() ? "{\"id\":\"" : ",{\"id\":\"") + id + "\",\"key\":\"" + puddle::pool::b64(key.data(), 32) + "\"}";
    return out.empty() ? NULL : strdup(out.c_str());
}

extern "C" void puddle_pools_open(puddle_ctx *ctx)
{
    auto p = std::make_unique<Pools>(ctx);
    puddle::pool::Signer me;
    char id[PUDDLE_USER_ID_LEN + 1];
    puddle_identity_id(ctx->identity, id);
    me.id = id;
    puddle_identity_public(ctx->identity, me.pub.data(), NULL, NULL);
    p->key = me.pub;
    puddle_identity *identity = ctx->identity;
    me.sign = [identity](const std::string &data, unsigned char sig[64]) {
        return puddle_identity_sign(identity, data.data(), data.size(), sig) == 0;
    };
    me.chain = [identity] {
        size_t len = 0;
        char *text = puddle_identity_chain(identity, &len);
        std::string out(text ? text : "", text ? len : 0);
        free(text);
        return out;
    };
    me.unseal = [identity](const std::string &info, const unsigned char enc[32], const unsigned char ct[48], Key *out) {
        puddle_hpke h;
        return puddle_identity_open_seal(identity, enc, info.data(), info.size(), &h) == 0 &&
               puddle_hpke_open(&h, NULL, 0, ct, 48, out->data()) == 0;
    };
    p->peer = std::make_unique<Peer>(me, p->net, ctx->store, ctx->storage);
    ctx->pools = p->peer.get();
    ctx->pool_key = pool_key;
    std::lock_guard<std::mutex> hold(g_mu);
    g_pools[ctx] = std::move(p);
}

extern "C" void puddle_pools_start(puddle_ctx *ctx)
{
    if (!ctx->pools || ctx->pools_worker)
        return;
    Worker *w = new Worker;
    ctx->pools_worker = w;
    w->thread = std::thread(run, ctx, w);
}

extern "C" void puddle_pools_stop(puddle_ctx *ctx)
{
    Worker *w = (Worker *)ctx->pools_worker;
    if (!w)
        return;
    {
        std::lock_guard<std::mutex> hold(w->mu);
        w->stop = true;
    }
    w->wake.notify_all();
    w->thread.join();
    delete w;
    ctx->pools_worker = NULL;
}

extern "C" void puddle_pools_close(puddle_ctx *ctx)
{
    puddle_pools_stop(ctx);
    ctx->pools = NULL;
    std::lock_guard<std::mutex> hold(g_mu);
    g_pools.erase(ctx);
}
