#include "node.h"

#include "base/log.h"
#include "base/address.h"
#include "http/send.h"
#include "platform/clock.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <map>
#include <stdio.h>

using puddle::pool::json_get;
using puddle::pool::json_get_raw;
using puddle::pool::json_items;
using puddle::pool::json_str;
using puddle::pool::Key;
using puddle::pool::Peer;
using puddle::pool::Replica;

namespace levee::node {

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

std::string make_code(puddle_storage *st)
{
    unsigned char raw[16];
    char code[33];
    if (RAND_bytes(raw, sizeof raw) != 1)
        return "";
    pp_hex_encode(raw, sizeof raw, code);
    return keep(st, "code", std::string(",\"code\":\"") + code + "\"") ? code : "";
}

std::string open_code(puddle_storage *st)
{
    std::string code;
    return json_get(record(st, "code"), "code", &code) && !code.empty() ? code : make_code(st);
}

std::string node_link(const NodeKey &k, const std::string &address, const std::string &code)
{
    return "levee://" + address + "?node=" + k.id + "&key=" + base32(k.sign.data(), 32) + "&seal=" + base32(k.seal.data(), 32) +
           (code.empty() ? "" : "&code=" + code);
}

bool Home::open(const std::string &data_dir, std::string &err, bool serve)
{
    dir = data_dir + "/node";
    std::error_code ec;
    if (std::filesystem::create_directories(dir, ec))
        std::filesystem::permissions(dir, std::filesystem::perms::owner_all, ec);
    char why[300] = "";
    st = puddle_storage_open_files(dir.c_str(), why, sizeof why);
    if (!st) {
        err = why;
        return false;
    }
    if (!node_key(st, &key)) {
        err = "cannot read or make the node's key in " + dir;
        return false;
    }
    if (!serve)
        return true;
    store = puddle_store_open_with(st, dir.c_str(), why, sizeof why);
    if (!store)
        err = why;
    return store != nullptr;
}

Home::~Home()
{
    if (store)
        puddle_store_close(store);
    if (st)
        puddle_storage_close(st);
}

bool release(puddle_storage *st)
{
    return puddle_record_remove(st, COLLECTION, "owner") == 0 && puddle_record_remove(st, COLLECTION, "code") == 0;
}

/* How the node calls seeders: signed with its key and sealed, the answer needing their receipt. */
struct Node::Net : puddle::pool::Transport {
    pp_signer me{}; /* a key of its own, with no chain: what signs is the node's id */
    Node *node;
    int call(const puddle::pool::Remote &to, const std::string &method, const std::string &target, const std::string &body,
             std::string *reply) override
    {
        puddle_address addr;
        if (puddle_address_parse(to.address.c_str(), &addr) != 0)
            return 0;
        puddle_send_opts o = {};
        o.peer_pub = to.sign.data();
        o.seal_pub = to.seal.data();
        o.max_body = 1024 * 1024;
        puddle_net_reply r = {};
        puddle_net_send(&addr, method.c_str(), target.c_str(), body.empty() ? nullptr : body.data(), body.size(), &me,
                        to.id.c_str(), &o, &r);
        int status = r.result == PUDDLE_NET_OK ? r.status : 0;
        reply->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        node->sent_ += body.size();
        node->received_ += reply->size();
        puddle_net_reply_free(&r);
        return status;
    }
};

Node::Node(const Config &cfg, const std::string &dir, const NodeKey &key, puddle_store *store, puddle_storage *st)
    : cfg_(cfg), dir_(dir), key_(key), st_(st), net_(std::make_unique<Net>()), replay_(puddle_replay_new(0)),
      strangers_(puddle_bucket_new(5, 50)), started_(puddle_wall_ms())
{
    net_->node = this;
    pp_signer_from_seed(&net_->me, key_.id.c_str(), key_.seed);

    puddle::pool::Signer me;
    me.id = key_.id;
    me.pub = key_.sign;
    me.sign = [this](const std::string &data, unsigned char sig[64]) {
        return pp_ed25519_sign(key_.seed, data.data(), data.size(), sig) == 0;
    };
    /* no chain and no unseal: it is not a member, and holds no Pool keys */
    puddle::pool::Options o;
    o.always_seeds = true;
    o.admin_only = !cfg_.roles.seed;
    peer_ = std::make_unique<Peer>(me, *net_, store, st, o);
    if (cfg_.roles.voice && (voice_ = Voice::make(cfg_, *peer_)))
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

bool Node::mine(const Request &req) const
{
    if (req.path.rfind("/lagoon/v1/", 0) == 0)
        return true;
    if (req.path.rfind("/pool/v1/", 0) != 0 || !(cfg_.roles.seed || cfg_.roles.voice))
        return false;
    puddle_reqsig claimed;
    return !req.seal.empty() && puddle_reqsig_parse(req.signature.c_str(), &claimed) == 0 && opens(req, claimed);
}

/* ---- who may ask ---- */

bool Node::opens(const Request &req, const puddle_reqsig &claimed) const
{
    const size_t len = req.body.size();
    if (len && len < PUDDLE_SEAL_TAG_LEN)
        return false;
    std::string out(len ? len - PUDDLE_SEAL_TAG_LEN : 0, '\0');
    unsigned char answer_key[32];
    return pp_open_request(req.seal.c_str(), key_.seal_secret.data(), claimed.id, key_.id.c_str(), claimed.nonce,
                           req.method.c_str(), req.target.c_str(), (const unsigned char *)req.body.data(), len,
                           (unsigned char *)out.data(), answer_key) == 0;
}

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
    auto space = std::filesystem::space(dir_, ec);
    uint64_t used = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(dir_, ec);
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
    return "{\"id\":\"" + key_.id + "\",\"version\":\"" LEVEE_VERSION "\",\"address\":" + json_str(address_with_port(cfg_.address)) +
           ",\"seed\":" + (cfg_.roles.seed ? "true" : "false") + ",\"voice\":" + (voice_ ? "true" : "false") +
           ",\"store\":" + (cfg_.roles.store ? "true" : "false") + ",\"copy\":" + (cfg_.roles.store ? "true" : "false") + ",\"copy_rev\":\"" + std::to_string(started_) + "." +
           std::to_string(copy_changes_.load()) + "\"" + ",\"relay\":" + (cfg_.roles.relay ? "true" : "false") +
           ",\"location\":" + json_str(cfg_.location) + ",\"started\":" + std::to_string(started_) + ",\"disk_used\":" + std::to_string(used) +
           ",\"disk_free\":" + std::to_string(ec ? 0 : space.available) + ",\"received\":" + std::to_string(received_.load()) +
           ",\"sent\":" + std::to_string(sent_.load()) + ",\"pools\":[" + pools + "]}";
}

int Node::lagoon(const std::string &path, const std::string &method, const std::string &sender, const std::string &body,
                 std::string *out)
{
    if (path == "relay" && method == "POST") { /* have us relay for the owner: the join link for it */
        std::string link = cfg_.roles.relay && relay_link_ ? relay_link_() : "";
        if (link.empty())
            return 409;
        *out = "{\"link\":" + json_str(link) + "}";
        return 200;
    }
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
        drop_backups();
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
    if (path != "pools/add" || !(cfg_.roles.seed || cfg_.roles.voice))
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

Answer Node::respond(const Request &req)
{
    const Answer nothing;
    const std::string &path = req.path, &method = req.method;
    const bool managing = path.rfind("/lagoon/v1/", 0) == 0,
               pools = path.rfind("/pool/v1/", 0) == 0 && (cfg_.roles.seed || cfg_.roles.voice);
    if ((!managing && !pools) || (method != "GET" && method != "POST"))
        return nothing;
    const unsigned char *body = (const unsigned char *)req.body.data();
    const size_t len = req.body.size();

    /* every request is sealed to us and signed (spec/09): open it, then see who signed */
    puddle_reqsig claimed, sig;
    if (req.seal.empty() || puddle_reqsig_parse(req.signature.c_str(), &claimed) != 0)
        return nothing;
    std::string opened(len >= PUDDLE_SEAL_TAG_LEN ? len - PUDDLE_SEAL_TAG_LEN : 0, '\0');
    unsigned char answer_key[32];
    if ((len && len < PUDDLE_SEAL_TAG_LEN) ||
        pp_open_request(req.seal.c_str(), key_.seal_secret.data(), claimed.id, key_.id.c_str(), claimed.nonce, method.c_str(),
                        req.target.c_str(), body, len, (unsigned char *)opened.data(), answer_key) != 0)
        return nothing;

    struct Look {
        Node *node;
        const std::string *path, *body;
    } look = { this, &path, &opened };
    auto lookup = [](void *user, const char *sender, const char *kid, unsigned char pub[32]) -> int {
        Look *l = (Look *)user;
        const std::string &p = *l->path;
        if (p == "/lagoon/v1/claim")
            return l->node->claim_key(*l->body, sender, kid, pub);
        if (p.rfind("/lagoon/v1/recover/", 0) == 0)
            return l->node->recovery_key(kid, pub);
        if (p.rfind("/lagoon/", 0) == 0)
            return l->node->owner_key(sender, kid, pub);
        /* joining a Pool, which a stranger does with an invite; joining a voice room (".../voice/join") is a member's */
        if (p.size() > 14 && p.compare(p.size() - 5, 5, "/join") == 0 && p.find("/voice/") == std::string::npos)
            return l->node->join_key(*l->body, sender, kid, pub);
        return l->node->pool_key(sender, kid, pub);
    };
    int64_t now = puddle_wall_ms();
    puddle_authn a = puddle_reqsig_authenticate(req.signature.c_str(), method.c_str(), req.target.c_str(), body, len,
                                                key_.id.c_str(), lookup, &look, replay_, now, &sig);
    if (a == PUDDLE_AUTHN_REJECT) {
        puddle_log(PUDDLE_LOG_DEBUG, "%s %s from %.8s: not let in", method.c_str(), path.c_str(), claimed.id);
        return nothing;
    }

    Answer answer;
    if (a == PUDDLE_AUTHN_SKEW) {
        answer.status = 401;
        answer.body = "{\"error\":\"clock_skew\",\"now\":" + std::to_string(now) + "}";
    } else if (a == PUDDLE_AUTHN_REPLAYED) {
        answer.status = 401;
        answer.body = "{\"error\":\"replayed\"}";
    } else if (a != PUDDLE_AUTHN_OK) {
        answer.status = 503;
        answer.body = "{\"error\":\"busy\"}";
    } else {
        received_ += opened.size();
        if (managing) {
            std::string what = path.substr(strlen("/lagoon/v1/"));
            Request inner = req;
            inner.body = opened;
            if (what == "copy" || what.rfind("copy/", 0) == 0)
                answer = copy(inner, what);
            else if (what.rfind("backups", 0) == 0)
                answer = backups(inner, what, false);
            else if (what.rfind("recover/", 0) == 0)
                answer = backups(inner, what.substr(8), true);
            else
                answer.status = lagoon(what, method, sig.id, opened, &answer.body);
        } else {
            puddle::pool::Answer r = peer_->handle(sig.id, method, path.substr(strlen("/pool/v1/")), opened);
            answer.status = r.status;
            answer.body = std::move(r.body);
        }
        sent_ += answer.body.size();
        puddle_log(PUDDLE_LOG_DEBUG, "answered %s %s from %.8s with %d", method.c_str(), path.c_str(), sig.id, answer.status);
    }

    /* sealed back to the asker, with our receipt for exactly what is sent */
    std::string sealed(puddle_seal_answer_len(answer.body.size()), '\0');
    Answer out;
    out.status = 500;
    if (puddle_seal_answer(answer_key, answer.status, answer.body.data(), answer.body.size(), (unsigned char *)sealed.data()) != 0)
        return out;
    char hash[65], receipt[PP_RECEIPT_MAX];
    pp_sha256_hex(sealed.data(), sealed.size(), hash);
    pp_signer signer;
    pp_signer_from_seed(&signer, key_.id.c_str(), key_.seed);
    if (pp_receipt_sign(&signer, sig.nonce, answer.status, hash, receipt, sizeof receipt) != 0)
        return out;
    out.status = answer.status;
    out.type = PUDDLE_SEALED_TYPE;
    out.receipt = receipt;
    out.body = std::move(sealed);
    return out;
}

/* ---- backups (store) ---- */

namespace {

constexpr size_t BACKUP_CHUNK = 512 * 1024;

/* "<device>.<made ms>.puddle": nothing that could leave the folder */
bool backup_name(const std::string &n)
{
    if (n.empty() || n.size() > 100 || n[0] == '.' || n.size() < 7 || n.compare(n.size() - 7, 7, ".puddle") != 0)
        return false;
    return std::all_of(n.begin(), n.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-'; });
}

std::string query(const std::string &target, const std::string &name)
{
    size_t at = target.find('?');
    while (at != std::string::npos) {
        size_t end = target.find('&', at + 1);
        std::string part = target.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
        if (part.compare(0, name.size() + 1, name + "=") == 0)
            return part.substr(name.size() + 1);
        at = end;
    }
    return "";
}

bool number(const std::string &s, uint64_t *out)
{
    if (s.empty() || s.size() > 18 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    *out = strtoull(s.c_str(), nullptr, 10);
    return true;
}

/* newest first by name within a device, which carries the time it was made */
std::vector<std::pair<std::string, uint64_t>> kept(const std::string &dir)
{
    std::vector<std::pair<std::string, uint64_t>> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string n = it->path().filename().string();
        std::error_code e;
        if (backup_name(n))
            out.emplace_back(n, (uint64_t)it->file_size(e));
    }
    std::sort(out.rbegin(), out.rend());
    return out;
}

} // namespace

bool Node::recovery_key(const std::string &kid, unsigned char pub[32])
{
    Owner o = owner(st_);
    std::vector<Key> keys;
    Key enc;
    uint64_t seq;
    if (!cfg_.roles.store || o.id.empty() || !puddle_bucket_take(strangers_, puddle_mono_ms()) ||
        !puddle::pool::chain_keys(o.chain, o.id, &keys, &enc, &seq) || !named(keys.back(), kid))
        return false;
    memcpy(pub, keys.back().data(), 32);
    return true;
}

void Node::drop_backups()
{
    std::lock_guard<std::mutex> hold(backups_mu_);
    std::error_code ec;
    std::filesystem::remove_all(dir_ + "/backups", ec);
    std::filesystem::remove_all(dir_ + "/copy", ec);
}

Answer Node::backups(const Request &req, const std::string &what, bool readonly)
{
    Answer a;
    if (!cfg_.roles.store)
        return a;
    std::lock_guard<std::mutex> hold(backups_mu_);
    const std::string dir = dir_ + "/backups";
    std::error_code ec;
    if (std::filesystem::create_directories(dir, ec))
        std::filesystem::permissions(dir, std::filesystem::perms::owner_all, ec);
    const bool get = req.method == "GET";
    if (get && what == "backups") {
        a.status = 200;
        a.body = "{\"backups\":[";
        for (const auto &[n, size] : kept(dir))
            a.body += (a.body.back() == '[' ? "" : ",") + ("{\"name\":\"" + n + "\",\"size\":" + std::to_string(size) + "}");
        a.body += "]}";
        return a;
    }
    if (get && what == "backups/get") {
        std::string name = query(req.target, "name");
        uint64_t at = 0;
        if (!backup_name(name) || !number(query(req.target, "at"), &at))
            return a;
        FILE *f = fopen((dir + "/" + name).c_str(), "rb");
        if (!f)
            return a;
        a.body.resize(BACKUP_CHUNK);
        a.body.resize(fseeko(f, (off_t)at, SEEK_SET) == 0 ? fread(a.body.data(), 1, BACKUP_CHUNK, f) : 0);
        fclose(f);
        a.status = 200;
        return a;
    }
    if (readonly || get)
        return a;
    if (what == "backups/delete") {
        std::string name;
        if (!json_get(req.body, "name", &name) || !backup_name(name))
            a.status = 400;
        else {
            std::filesystem::remove(dir + "/" + name, ec);
            a.status = 200;
            a.body = "{}";
        }
        return a;
    }
    if (what != "backups/put")
        return a;
    /* a piece at a time, in order: {name, at, total} in the query, the bytes in the body */
    std::string name = query(req.target, "name");
    uint64_t at = 0, total = 0;
    if (!backup_name(name) || !number(query(req.target, "at"), &at) || !number(query(req.target, "total"), &total) ||
        req.body.size() > BACKUP_CHUNK || at + req.body.size() > total) {
        a.status = 400;
        return a;
    }
    const std::string part = dir + "/" + name + ".part";
    uint64_t have = std::filesystem::exists(part, ec) ? (uint64_t)std::filesystem::file_size(part, ec) : 0;
    if (at == 0 && have) { /* starting over, and any other unfinished one from that device with it */
        std::filesystem::remove(part, ec);
        have = 0;
    }
    if (at == 0) {
        const std::string device = name.substr(0, name.find('.') + 1);
        for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::string n = it->path().filename().string();
            std::error_code e;
            if (n.compare(0, device.size(), device) == 0 && n.size() > 5 && n.compare(n.size() - 5, 5, ".part") == 0)
                std::filesystem::remove(it->path(), e);
        }
    }
    if (at != have) {
        a.status = 409;
        a.body = "{\"have\":" + std::to_string(have) + "}";
        return a;
    }
    FILE *f = fopen(part.c_str(), "ab");
    bool ok = f && fwrite(req.body.data(), 1, req.body.size(), f) == req.body.size();
    ok = (!f || fclose(f) == 0) && ok;
    if (!ok) {
        a.status = 507;
        return a;
    }
    if (at + req.body.size() == total) {
        std::filesystem::rename(part, dir + "/" + name, ec);
        if (ec) {
            a.status = 500;
            return a;
        }
        /* keep the newest few from each device */
        std::map<std::string, unsigned> seen;
        for (const auto &[n, size] : kept(dir))
            if (cfg_.store_keep && ++seen[n.substr(0, n.find('.'))] > cfg_.store_keep)
                std::filesystem::remove(dir + "/" + n, ec);
    }
    a.status = 200;
    a.body = "{}";
    return a;
}

/* ---- the copy of the owner's history (store) ----
 * Objects under names the Puddle makes, "<kind>.<lane>.<content>", each encrypted before it left: we can't read them, and
 * only keep, list, hand back and delete. copy/<first two of the lane>/<name>. */

namespace {

constexpr size_t COPY_PAGE = 1000;

/* "c.<32>.<32>": one letter, then two parts of a-z and 2-7, so nothing can leave the folder */
bool copy_name(const std::string &n)
{
    if (n.size() != 67 || n[0] < 'a' || n[0] > 'z' || n[1] != '.' || n[34] != '.')
        return false;
    for (size_t i = 2; i < n.size(); i++)
        if (i != 34 && !((n[i] >= 'a' && n[i] <= 'z') || (n[i] >= '2' && n[i] <= '7')))
            return false;
    return true;
}

std::string copy_path(const std::string &root, const std::string &name) { return root + "/" + name.substr(2, 2) + "/" + name; }

/* The names after `after`, a page of them, in the order of (shard, name). `more`: there are others. */
std::vector<std::pair<std::string, uint64_t>> copy_list(const std::string &root, const std::string &after, bool *more)
{
    std::vector<std::pair<std::string, uint64_t>> out;
    std::vector<std::string> shards;
    std::error_code ec;
    const std::string from = copy_name(after) ? after.substr(2, 2) : "";
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().string() >= from)
            shards.push_back(it->path().filename().string());
    std::sort(shards.begin(), shards.end());
    *more = false;
    for (const std::string &shard : shards) {
        std::vector<std::pair<std::string, uint64_t>> here;
        std::error_code e;
        for (std::filesystem::directory_iterator it(root + "/" + shard, e), end; !e && it != end; it.increment(e)) {
            const std::string n = it->path().filename().string();
            std::error_code se;
            if (copy_name(n) && (shard != from || n > after))
                here.emplace_back(n, (uint64_t)it->file_size(se));
        }
        std::sort(here.begin(), here.end());
        for (auto &one : here) {
            if (out.size() == COPY_PAGE) {
                *more = true;
                return out;
            }
            out.push_back(std::move(one));
        }
    }
    return out;
}

} // namespace

Answer Node::copy(const Request &req, const std::string &what)
{
    Answer a;
    if (!cfg_.roles.store)
        return a;
    std::lock_guard<std::mutex> hold(backups_mu_);
    const std::string root = dir_ + "/copy";
    std::error_code ec;
    const bool get = req.method == "GET";
    if (get && what == "copy") {
        bool more = false;
        a.body = "{\"objects\":[";
        for (const auto &[n, size] : copy_list(root, query(req.target, "after"), &more))
            a.body += (a.body.back() == '[' ? "" : ",") + ("{\"name\":\"" + n + "\",\"size\":" + std::to_string(size) + "}");
        a.body += std::string("],\"more\":") + (more ? "true" : "false") + "}";
        a.status = 200;
        return a;
    }
    if (get && what == "copy/get") {
        const std::string name = query(req.target, "name");
        uint64_t at = 0;
        if (!copy_name(name) || !number(query(req.target, "at"), &at))
            return a;
        FILE *f = fopen(copy_path(root, name).c_str(), "rb");
        if (!f)
            return a;
        a.body.resize(BACKUP_CHUNK);
        a.body.resize(fseeko(f, (off_t)at, SEEK_SET) == 0 ? fread(a.body.data(), 1, BACKUP_CHUNK, f) : 0);
        fclose(f);
        a.status = 200;
        return a;
    }
    if (get)
        return a;
    if (what == "copy/delete") { /* {"names": [...]} or {"all": true} */
        copy_changes_++;
        std::string raw;
        if (json_get_raw(req.body, "all", &raw) && raw == "true") {
            std::filesystem::remove_all(root, ec);
        } else if (json_get_raw(req.body, "names", &raw)) {
            for (const std::string &quoted : json_items(raw)) {
                const std::string name = quoted.size() > 2 ? quoted.substr(1, quoted.size() - 2) : "";
                if (copy_name(name))
                    std::filesystem::remove(copy_path(root, name), ec);
            }
        } else {
            a.status = 400;
            return a;
        }
        a.status = 200;
        a.body = "{}";
        return a;
    }
    if (what != "copy/put")
        return a;
    /* as a backup is sent: {name, at, total} in the query, a piece in the body, in order */
    const std::string name = query(req.target, "name");
    uint64_t at = 0, total = 0;
    if (!copy_name(name) || !number(query(req.target, "at"), &at) || !number(query(req.target, "total"), &total) ||
        req.body.size() > BACKUP_CHUNK || at + req.body.size() > total) {
        a.status = 400;
        return a;
    }
    for (const std::string &d : { root, root + "/" + name.substr(2, 2) })
        if (std::filesystem::create_directory(d, ec))
            std::filesystem::permissions(d, std::filesystem::perms::owner_all, ec);
    const std::string path = copy_path(root, name), part = path + ".part";
    if (at == 0)
        std::filesystem::remove(part, ec);
    const uint64_t have = std::filesystem::exists(part, ec) ? (uint64_t)std::filesystem::file_size(part, ec) : 0;
    if (at != have) {
        a.status = 409;
        a.body = "{\"have\":" + std::to_string(have) + "}";
        return a;
    }
    FILE *f = fopen(part.c_str(), "ab");
    bool ok = f && fwrite(req.body.data(), 1, req.body.size(), f) == req.body.size();
    ok = (!f || fclose(f) == 0) && ok;
    if (ok && at + req.body.size() == total) {
        std::filesystem::rename(part, path, ec);
        ok = !ec;
        copy_changes_++;
    }
    if (!ok) {
        a.status = 507;
        return a;
    }
    a.status = 200;
    a.body = "{}";
    return a;
}

} // namespace levee::node
