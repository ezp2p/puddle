#include "node.h"

#include "base/log.h"
#include "core/link.h"
#include "http/client.h"
#include "platform/clock.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>

using puddle::pool::json_get;
using puddle::pool::json_get_raw;
using puddle::pool::json_items;
using puddle::pool::json_str;
using puddle::pool::Key;
using puddle::pool::Peer;
using puddle::pool::Replica;

namespace lagoon {

static const char *const COLLECTION = "lagoon";

static std::string record(puddle_storage *st, const char *name)
{
    char *data = nullptr;
    size_t len = 0;
    if (puddle_record_get(st, COLLECTION, name, &data, &len) != 0)
        return "";
    std::string out(data, len);
    free(data);
    int64_t v = 0;
    if (!puddle::pool::json_get_int(out, "v", &v) || v > RECORD_VERSION) {
        puddle_log(PUDDLE_LOG_WARN, "%s was written by a newer Lagoon than this one; update to use it", name);
        return "";
    }
    return out;
}

static bool keep(puddle_storage *st, const char *name, const std::string &fields)
{
    std::string rec = "{\"v\":" + std::to_string(RECORD_VERSION) + fields + "}";
    return puddle_record_put(st, COLLECTION, name, rec.data(), rec.size()) == 0;
}

static std::string base32(const unsigned char *p, size_t n)
{
    char out[128];
    return pp_base32_encode(p, n, out, sizeof out) ? out : "";
}

bool node_key(puddle_storage *st, NodeKey *k)
{
    char *data = nullptr;
    size_t len = 0;
    int have = puddle_secret_get(st, "node-key", &data, &len);
    if (have == 0 && len == 32) {
        memcpy(k->seed, data, 32);
    } else if (have == 1) {
        if (RAND_bytes(k->seed, 32) != 1 || puddle_secret_put(st, "node-key", k->seed, 32) != 0)
            have = -1;
    } else {
        have = -1; /* damaged or unreadable: never replaced, or every Pool would have to add it again */
    }
    if (data)
        OPENSSL_clear_free(data, len);
    if (have < 0 || pp_ed25519_public(k->seed, k->sign.data()) != 0 ||
        pp_seal_key_from_seed(k->seed, "lagoon-seal-v1", k->seal_secret.data(), k->seal.data()) != 0)
        return false;
    k->id = puddle::pool::node_id(k->sign);
    return true;
}

Owner owner(puddle_storage *st)
{
    Owner o;
    std::string rec = record(st, "owner");
    if (!json_get(rec, "id", &o.id) || !json_get(rec, "chain", &o.chain))
        return Owner();
    return o;
}

std::string make_link(puddle_storage *st, const NodeKey &k, const std::string &address)
{
    unsigned char raw[16];
    char code[33];
    if (address.empty() || RAND_bytes(raw, sizeof raw) != 1)
        return "";
    pp_hex_encode(raw, sizeof raw, code);
    if (!keep(st, "code", std::string(",\"code\":\"") + code + "\""))
        return "";
    return "lagoon://" + address + "?id=" + k.id + "&key=" + base32(k.sign.data(), 32) + "&seal=" + base32(k.seal.data(), 32) +
           "&code=" + code;
}

bool release(puddle_storage *st)
{
    return puddle_record_remove(st, COLLECTION, "owner") == 0 && puddle_record_remove(st, COLLECTION, "code") == 0;
}

/* How the node calls seeders: signed with its key and sealed, the answer needing their receipt. */
struct Node::Net : puddle::pool::Transport {
    puddle_devkey dev{};
    Node *node;
    int call(const puddle::pool::Remote &to, const std::string &method, const std::string &target, const std::string &body,
             std::string *reply) override
    {
        puddle_address addr;
        if (puddle_address_parse(to.address.c_str(), &addr) != 0)
            return 0;
        puddle_net_opts o = {};
        o.peer_pub = to.sign.data();
        o.seal_pub = to.seal.data();
        o.as_device = &dev; /* a key of its own, with no chain: what signs is the node's id */
        o.direct = 1;
        o.max_body = 1024 * 1024;
        puddle_net_reply r = {};
        puddle_net_request(&addr, method.c_str(), target.c_str(), body.empty() ? nullptr : body.data(), body.size(), nullptr,
                           to.id.c_str(), &o, &r);
        int status = r.result == PUDDLE_NET_OK ? r.status : 0;
        reply->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        node->sent_ += body.size();
        node->received_ += reply->size();
        puddle_net_reply_free(&r);
        return status;
    }
};

Node::Node(const Config &cfg, const NodeKey &key, puddle_store *store, puddle_storage *st)
    : cfg_(cfg), key_(key), st_(st), net_(std::make_unique<Net>()), replay_(puddle_replay_new(0)),
      strangers_(puddle_bucket_new(5, 50)), started_(puddle_wall_ms())
{
    net_->node = this;
    memcpy(net_->dev.priv, key_.seed, 32);
    memcpy(net_->dev.pub, key_.sign.data(), 32);
    snprintf(net_->dev.id, sizeof net_->dev.id, "%s", key_.id.c_str());

    puddle::pool::Signer me;
    me.id = key_.id;
    me.pub = key_.sign;
    me.sign = [this](const std::string &data, unsigned char sig[64]) {
        return pp_ed25519_sign(key_.seed, data.data(), data.size(), sig) == 0;
    };
    /* no chain and no unseal: it is not a member, and holds no Pool keys */
    puddle::pool::Options o;
    o.always_seeds = true;
    o.admin_only = !cfg_.seed;
    peer_ = std::make_unique<Peer>(me, *net_, store, st, o);
    if (cfg_.voice && (voice_ = Voice::make(cfg_, *peer_)))
        peer_->serve_voice([this](const std::string &pool, const std::string &member, const std::string &what, const std::string &body) {
            return voice_->handle(pool, member, what, body);
        });
}

Node::~Node()
{
    voice_.reset();
    peer_.reset();
    puddle_replay_free(replay_);
    puddle_bucket_free(strangers_);
}

size_t Node::body_limit(const puddle_request &req) const
{
    std::string path = req.path;
    if (strcmp(req.method, "POST") != 0)
        return 0;
    if (path.rfind("/lagoon/v1/", 0) == 0)
        return path == "/lagoon/v1/pools/add" ? 2 << 20 : 128 * 1024;
    if (path.rfind("/pool/v1/", 0) != 0)
        return 0;
    if (path.find("/files/") != std::string::npos)
        return 640 * 1024; /* a manifest or a chunk */
    return path.find("/events/push") != std::string::npos ? 256 * 1024 : 128 * 1024;
}

/* ---- who may ask ---- */

static bool named(const Key &k, const std::string &kid)
{
    char mine[65];
    pp_key_id(k.data(), mine);
    return kid == mine;
}

/* The chain in the body, if it is the sender's and the request is signed with its newest key. */
static bool body_chain(const std::string &body, const std::string &sender, const std::string &kid, std::string *chain,
                       unsigned char pub[32])
{
    std::vector<Key> keys;
    Key enc;
    uint64_t seq;
    if (!json_get(body, "chain", chain) || !puddle::pool::chain_keys(*chain, sender, &keys, &enc, &seq) ||
        !named(keys.back(), kid))
        return false;
    memcpy(pub, keys.back().data(), 32);
    return true;
}

static bool code_matches(puddle_storage *st, const std::string &body)
{
    std::string want, got, rec = record(st, "code");
    return json_get(rec, "code", &want) && json_get(body, "code", &got) && want.size() == got.size() &&
           CRYPTO_memcmp(want.data(), got.data(), want.size()) == 0;
}

/* Becoming the owner takes the code from the link. The owner, having changed keys, only needs the longer chain: one that
 * starts with the chain we hold, so an old key can't take the place of a new one. */
bool Node::claim_key(const std::string &body, const std::string &sender, const std::string &kid, unsigned char pub[32])
{
    Owner o = owner(st_);
    bool mine = !o.id.empty() && o.id == sender;
    if (!mine && !(o.id.empty() && code_matches(st_, body)))
        return false;
    if (mine && !puddle_bucket_take(strangers_, puddle_mono_ms()))
        return false;
    std::string chain;
    return body_chain(body, sender, kid, &chain, pub) && (!mine || chain.rfind(o.chain, 0) == 0);
}

bool Node::owner_key(const std::string &sender, const std::string &kid, unsigned char pub[32])
{
    Owner o = owner(st_);
    std::vector<Key> keys;
    Key enc;
    uint64_t seq;
    if (o.id.empty() || o.id != sender || !puddle::pool::chain_keys(o.chain, sender, &keys, &enc, &seq) || !named(keys.back(), kid))
        return false;
    memcpy(pub, keys.back().data(), 32);
    return true;
}

bool Node::pool_key(const std::string &sender, const std::string &kid, unsigned char pub[32])
{
    Key k;
    if (!peer_->knows(sender, kid, &k))
        return false;
    memcpy(pub, k.data(), 32);
    return true;
}

/* A join proves itself by the chain it carries, as on a Puddle. */
bool Node::join_key(const std::string &body, const std::string &sender, const std::string &kid, unsigned char pub[32])
{
    std::string chain;
    return puddle_bucket_take(strangers_, puddle_mono_ms()) && body_chain(body, sender, kid, &chain, pub);
}

/* ---- the owner's routes ---- */

/* Stop holding a Pool, and delete what was kept of it. */
void Node::drop(const std::string &pool)
{
    std::vector<std::string> logs;
    peer_->with(pool, [&](Replica &r) { logs = r.logs(); });
    peer_->forget(pool);
    for (const std::string &log : logs) {
        /* the Pool's signed events (storage/store.h keeps a log by its id until there is a history key, which we never have) */
        puddle_blob_remove_all(st_, ("chats/" + log).c_str());
    }
}

std::string Node::status()
{
    std::error_code ec;
    auto space = std::filesystem::space(cfg_.data_dir, ec);
    uint64_t used = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(cfg_.data_dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e;
        if (it->is_regular_file(e) && !e) {
            auto size = it->file_size(e);
            used += e ? 0 : size;
        }
    }
    std::string pools;
    for (const std::string &id : peer_->pools()) {
        size_t events = 0, files = 0, have = 0;
        uint64_t bytes = 0;
        bool listed = false;
        std::vector<std::string> blobs;
        peer_->with(id, [&](Replica &r) {
            listed = r.state().nodes.count(key_.id) != 0 || r.state().voice.count(key_.id) != 0;
            for (const std::string &log : r.logs())
                for (const puddle::pool::Event *e : r.log(log)) {
                    events++;
                    bytes += e->text.size() + e->sig.size();
                }
            for (const auto &[blob, ref] : r.blobs()) {
                files++;
                blobs.push_back(blob);
            }
        });
        for (const std::string &blob : blobs) {
            std::string text;
            puddle::pool::Manifest m;
            if (puddle::pool::whole_file(st_, id, blob) && puddle::pool::get_manifest(st_, id, blob, &text) &&
                puddle::pool::parse_manifest(text, &m)) {
                have++;
                bytes += (uint64_t)m.size;
            }
        }
        pools += (pools.empty() ? "" : ",") +
                 ("{\"pool\":\"" + id + "\",\"listed\":" + (listed ? "true" : "false") + ",\"events\":" + std::to_string(events) +
                  ",\"files\":" + std::to_string(files) + ",\"files_here\":" + std::to_string(have) +
                  ",\"bytes\":" + std::to_string(bytes) + "}");
    }
    return "{\"id\":\"" + key_.id + "\",\"version\":\"" LAGOON_VERSION "\",\"address\":" + json_str(cfg_.address) +
           ",\"seed\":" + (cfg_.seed ? "true" : "false") + ",\"voice\":" + (voice_ ? "true" : "false") +
           ",\"location\":" + json_str(cfg_.location) + ",\"started\":" + std::to_string(started_) + ",\"disk_used\":" + std::to_string(used) +
           ",\"disk_free\":" + std::to_string(ec ? 0 : space.available) + ",\"received\":" + std::to_string(received_.load()) +
           ",\"sent\":" + std::to_string(sent_.load()) + ",\"pools\":[" + pools + "]}";
}

int Node::lagoon(const std::string &path, const std::string &method, const std::string &sender, const std::string &body,
                 std::string *out)
{
    if (method == "GET") {
        if (path != "status")
            return 404;
        *out = status();
        return 200;
    }
    std::string pool;
    if (path == "claim") {
        std::lock_guard<std::mutex> hold(owner_mu_);
        std::string chain;
        Owner o = owner(st_);
        if (!json_get(body, "chain", &chain) || (!o.id.empty() && o.id != sender))
            return 404; /* someone else got there first */
        if (!keep(st_, "owner", ",\"id\":" + json_str(sender) + ",\"chain\":" + json_str(chain)))
            return 500;
        puddle_record_remove(st_, COLLECTION, "code"); /* it works once */
        if (o.id.empty())
            puddle_log(PUDDLE_LOG_INFO, "owned by %.12s from now on", sender.c_str());
        *out = "{}";
        return 200;
    }
    if (path == "release") {
        std::lock_guard<std::mutex> hold(owner_mu_);
        for (const std::string &id : peer_->pools())
            drop(id);
        if (!release(st_))
            return 500;
        *out = "{}";
        return 200;
    }
    if (!json_get(body, "pool", &pool) || !pp_id_valid(pool.c_str()))
        return 400;
    if (path == "pools/remove") {
        drop(pool);
        *out = "{}";
        return 200;
    }
    if (path != "pools/add")
        return 404;
    /* {"pool", "seeder"?: {id, address, sign, seal}, "events"?: [{event, sig}]}: where to fetch it from, and as much of its
     * admin log as the owner's Puddle cares to hand over (all of it, when we can't call that Puddle) */
    std::string seeder, events;
    puddle::pool::Remote r;
    if (json_get_raw(body, "seeder", &seeder)) {
        std::string sign, seal;
        puddle_address a;
        if (!json_get(seeder, "id", &r.id) || !pp_id_valid(r.id.c_str()) || !json_get(seeder, "address", &r.address) ||
            puddle_address_parse(r.address.c_str(), &a) != 0 || !json_get(seeder, "sign", &sign) ||
            !json_get(seeder, "seal", &seal) || !puddle::pool::unb64_key(sign, &r.sign) || !puddle::pool::unb64_key(seal, &r.seal))
            return 400;
    }
    if (r.id.empty())
        peer_->adopt(pool, "{}");
    else
        peer_->follow(pool, r);
    size_t taken = json_get_raw(body, "events", &events) ? peer_->copied(pool, json_items(events)) : 0;
    *out = "{\"taken\":" + std::to_string(taken) + "}";
    return 200;
}

/* ---- answering ---- */

size_t Node::respond(const puddle_request &req, const unsigned char *body, size_t len, char *out, size_t cap, int *status,
                     puddle_big *big)
{
    auto not_found = [&] {
        *status = 404;
        return puddle_http_error(404, out, cap);
    };
    std::string path = req.path, method = req.method;
    bool mine = path.rfind("/lagoon/v1/", 0) == 0, pools = path.rfind("/pool/v1/", 0) == 0;
    if ((!mine && !pools) || (method != "GET" && method != "POST"))
        return not_found();

    /* every request is sealed to us and signed (spec/09): open it, then see who signed */
    puddle_reqsig claimed, sig;
    if (!req.seal[0] || puddle_reqsig_parse(req.signature, &claimed) != 0)
        return not_found();
    std::string opened(len >= PUDDLE_SEAL_TAG_LEN ? len - PUDDLE_SEAL_TAG_LEN : 0, '\0');
    unsigned char answer_key[32];
    if ((len && len < PUDDLE_SEAL_TAG_LEN) ||
        pp_open_request(req.seal, key_.seal_secret.data(), claimed.id, key_.id.c_str(), claimed.nonce, req.method, req.target,
                        body, len, (unsigned char *)opened.data(), answer_key) != 0)
        return not_found();

    struct Look {
        Node *node;
        const std::string *path, *body;
    } look = { this, &path, &opened };
    auto lookup = [](void *user, const char *sender, const char *kid, unsigned char pub[32]) -> int {
        Look *l = (Look *)user;
        const std::string &p = *l->path;
        if (p == "/lagoon/v1/claim")
            return l->node->claim_key(*l->body, sender, kid, pub);
        if (p.rfind("/lagoon/", 0) == 0)
            return l->node->owner_key(sender, kid, pub);
        /* joining a Pool, which a stranger does with an invite; joining a voice room (".../voice/join") is a member's */
        if (p.size() > 14 && p.compare(p.size() - 5, 5, "/join") == 0 && p.find("/voice/") == std::string::npos)
            return l->node->join_key(*l->body, sender, kid, pub);
        return l->node->pool_key(sender, kid, pub);
    };
    int64_t now = puddle_wall_ms();
    puddle_authn a = puddle_reqsig_authenticate(req.signature, req.method, req.target, body, len, key_.id.c_str(), lookup, &look,
                                                replay_, now, &sig);
    if (a == PUDDLE_AUTHN_REJECT) {
        puddle_log(PUDDLE_LOG_DEBUG, "%s %s from %.8s: not let in", req.method, req.path, claimed.id);
        return not_found();
    }

    std::string answer;
    if (a == PUDDLE_AUTHN_SKEW) {
        *status = 401;
        answer = "{\"error\":\"clock_skew\",\"now\":" + std::to_string(now) + "}";
    } else if (a == PUDDLE_AUTHN_REPLAYED) {
        *status = 401;
        answer = "{\"error\":\"replayed\"}";
    } else if (a != PUDDLE_AUTHN_OK) {
        *status = 503;
        answer = "{\"error\":\"busy\"}";
    } else {
        received_ += opened.size();
        if (mine) {
            *status = lagoon(path.substr(strlen("/lagoon/v1/")), method, sig.id, opened, &answer);
        } else {
            puddle::pool::Answer r = peer_->handle(sig.id, method, path.substr(strlen("/pool/v1/")), opened);
            *status = r.status;
            answer = std::move(r.body);
        }
        sent_ += answer.size();
        puddle_log(PUDDLE_LOG_DEBUG, "lagoon answered %s %s from %.8s with %d", req.method, req.path, sig.id, *status);
    }

    /* sealed back to the asker, with our receipt for exactly what is sent */
    std::string sealed(puddle_seal_answer_len(answer.size()), '\0');
    if (puddle_seal_answer(answer_key, *status, answer.data(), answer.size(), (unsigned char *)sealed.data()) != 0)
        return puddle_http_error(500, out, cap);
    char hash[65], receipt[PP_RECEIPT_MAX], header[PP_RECEIPT_MAX + 32];
    pp_sha256_hex(sealed.data(), sealed.size(), hash);
    pp_signer signer;
    pp_signer_from_seed(&signer, key_.id.c_str(), key_.seed);
    if (pp_receipt_sign(&signer, sig.nonce, *status, hash, receipt, sizeof receipt) != 0)
        return puddle_http_error(500, out, cap);
    snprintf(header, sizeof header, "X-Puddle-Receipt: %s\r\n", receipt);
    size_t head = puddle_http_head(*status, PUDDLE_SEALED_TYPE, header, sealed.size(), out, cap);
    if (!head)
        return puddle_http_error(500, out, cap);
    if (head + sealed.size() <= cap) {
        memcpy(out + head, sealed.data(), sealed.size());
        return head + sealed.size();
    }
    big->data = (unsigned char *)malloc(sealed.size());
    if (!big->data)
        return puddle_http_error(500, out, cap);
    memcpy(big->data, sealed.data(), sealed.size());
    big->len = sealed.size();
    return head;
}

} // namespace lagoon
