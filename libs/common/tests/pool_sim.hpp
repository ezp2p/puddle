#pragma once
/* Many peers in one process over a pretend network, for the tests of the Pool library and of programs built on it. */
#include "base/json.h"
#include "pool/peer.hpp"

#include <openssl/rand.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

using namespace puddle::pool;

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* ---- a pretend network ---- */

static int64_t clock_ms = 1800000000000LL;

struct Net;
struct Keyring { /* what a member signs with now, the roll key that makes the next, and the chain so far */
    Key seed{}, roll{};
    unsigned char enc[32];
    std::string chain, record;
};
struct Sim {
    std::shared_ptr<Keyring> keys;
    Signer signer;
    Key seed{}, seal{};
    std::string address;
    std::unique_ptr<Peer> peer;
    bool up = true;
    puddle_storage *storage = nullptr;
    ~Sim()
    {
        peer.reset();
        if (storage)
            puddle_storage_close(storage);
    }
};

struct Net : Transport {
    std::map<std::string, Sim *> at;
    std::string from;
    int drop_percent = 0;
    std::map<std::string, int> served;
    std::set<std::string> damaged; /* these serve events with a changed byte */
    std::mutex mu;
    int call(const Remote &to, const std::string &method, const std::string &target, const std::string &body, std::string *reply) override;
};

struct End : Transport { /* the network as one peer sees it */
    Net *net;
    Sim *me;
    int call(const Remote &to, const std::string &method, const std::string &target, const std::string &body, std::string *reply) override
    {
        Sim *them;
        {
            std::lock_guard<std::mutex> hold(net->mu);
            auto it = net->at.find(to.address);
            unsigned char r = 0;
            RAND_bytes(&r, 1);
            if (it == net->at.end() || !it->second->up || !me->up || r % 100 < net->drop_percent)
                return 0;
            them = it->second;
            net->served[them->signer.id]++;
        }
        Key k;
        char kid[65];
        pp_key_id(me->signer.pub.data(), kid);
        std::string path = target.substr(strlen("/pool/v1/"));
        bool join = method == "POST" && path.size() > 5 && path.compare(path.size() - 5, 5, "/join") == 0;
        if (!join && !them->peer->knows(me->signer.id, kid, &k))
            return 404;
        Answer a = them->peer->handle(me->signer.id, method, path, body);
        *reply = a.body;
        if (net->damaged.count(them->signer.id)) {
            size_t at = reply->find("\"enc\":\"");
            if (at != std::string::npos)
                (*reply)[at + 20] = (*reply)[at + 20] == 'x' ? 'y' : 'x';
        }
        return a.status;
    }
};
inline int Net::call(const Remote &, const std::string &, const std::string &, const std::string &, std::string *) { return 0; }

/* A member: an identity made from nothing but its chain's first record. */
static inline std::unique_ptr<Sim> sim(Net &net, std::vector<std::unique_ptr<End>> &ends, puddle_store *store = nullptr, bool node = false)
{
    auto s = std::make_unique<Sim>();
    RAND_bytes(s->seed.data(), 32);
    unsigned char roll[32], rollpub[32], next[32], enc[32], ikm[32];
    RAND_bytes(roll, 32);
    RAND_bytes(ikm, 32);
    Key sk;
    pp_x25519_derive(ikm, 32, sk.data(), enc);
    pp_ed25519_public(roll, rollpub);
    pp_sha256(rollpub, 32, next);
    pp_ed25519_public(s->seed.data(), s->signer.pub.data());
    s->keys = std::make_shared<Keyring>();
    s->keys->seed = s->seed;
    memcpy(s->keys->roll.data(), roll, 32);
    auto ring = s->keys;
    s->signer.sign = [ring](const std::string &d, unsigned char sig[64]) {
        return pp_ed25519_sign(ring->seed.data(), d.data(), d.size(), sig) == 0;
    };
    if (node) {
        s->signer.id = node_id(s->signer.pub);
    } else {
        char id[PP_ID_LEN + 1], hex[65];
        pp_user_id(s->signer.pub.data(), next, id);
        s->signer.id = id;
        pp_hex_encode(next, 32, hex);
        std::string record = "{\"type\":\"identity.inception\",\"seq\":0,\"signing\":\"" + b64(s->signer.pub.data(), 32) +
                             "\",\"encryption\":\"" + b64(enc, 32) + "\",\"next\":\"" + hex + "\",\"ts\":1800000000000}";
        unsigned char sig[64];
        pp_ed25519_sign(ring->seed.data(), record.data(), record.size(), sig);
        std::string chain = "{\"record\":" + record + ",\"sig\":\"" + b64(sig, 64) + "\"}\n";
        ring->chain = chain;
        ring->record = record;
        memcpy(ring->enc, enc, 32);
        s->signer.chain = [ring] { return ring->chain; };
        s->signer.unseal = [sk](const std::string &info, const unsigned char e[32], const unsigned char ct[48], Key *out) {
            pp_hpke h;
            return pp_hpke_receiver(e, sk.data(), info.data(), info.size(), &h) == 0 &&
                   pp_hpke_open(&h, NULL, 0, ct, 48, out->data()) == 0;
        };
    }
    s->address = "10.0.0.1:" + std::to_string(1000 + net.at.size());
    auto end = std::make_unique<End>();
    end->net = &net;
    end->me = s.get();
    Options o;
    o.now_ms = [] { return clock_ms; };
    o.always_seeds = node;
    s->storage = puddle_storage_open_memory();
    s->peer = std::make_unique<Peer>(s->signer, *end, store, s->storage, o);
    ends.push_back(std::move(end));
    net.at[s->address] = s.get();
    return s;
}

/* A new signing key, as a Puddle rolls it: the chain's next record. The old seed is handed back, as a thief would have it. */
static inline Key roll(Sim &s)
{
    Keyring &k = *s.keys;
    Key old = k.seed, seed, next_roll;
    RAND_bytes(seed.data(), 32);
    RAND_bytes(next_roll.data(), 32);
    unsigned char pub[32], rollpub[32], nextpub[32], next[32], h[32];
    pp_ed25519_public(seed.data(), pub);
    pp_ed25519_public(k.roll.data(), rollpub);
    pp_ed25519_public(next_roll.data(), nextpub);
    pp_sha256(nextpub, 32, next);
    pp_sha256(k.record.data(), k.record.size(), h);
    char prev[65], hex[65];
    pp_hex_encode(h, 32, prev);
    pp_hex_encode(next, 32, hex);
    std::string record = "{\"type\":\"identity.rotate\",\"seq\":1,\"prev\":\"" + std::string(prev) + "\",\"signing\":\"" + b64(pub, 32) +
                         "\",\"encryption\":\"" + b64(k.enc, 32) + "\",\"next\":\"" + hex + "\",\"roll\":\"" + b64(rollpub, 32) +
                         "\",\"ts\":1800000001000}";
    unsigned char sig[64], sig_roll[64], sig_prev[64];
    pp_ed25519_sign(seed.data(), record.data(), record.size(), sig);
    pp_ed25519_sign(k.roll.data(), record.data(), record.size(), sig_roll);
    pp_ed25519_sign(old.data(), record.data(), record.size(), sig_prev);
    k.chain += "{\"record\":" + record + ",\"sig\":\"" + b64(sig, 64) + "\",\"sig_roll\":\"" + b64(sig_roll, 64) + "\",\"sig_prev\":\"" +
               b64(sig_prev, 64) + "\"}\n";
    k.seed = seed;
    k.roll = next_roll;
    memcpy(s.signer.pub.data(), pub, 32);
    s.peer->rolled(s.signer.pub);
    return old;
}

static inline std::string channel_of(Sim &s, const std::string &pool)
{
    std::string c;
    s.peer->with(pool, [&](Replica &r) {
        if (!r.state().channels.empty())
            c = r.state().channels.begin()->first;
    });
    return c;
}

static inline std::vector<std::string> bodies(Sim &s, const std::string &pool, const std::string &channel)
{
    std::vector<std::string> out;
    s.peer->with(pool, [&](Replica &r) {
        for (const Event *e : r.log(channel))
            if (e->type == "message") {
                Content m;
                out.push_back(s.peer->read(pool, *e, &m) ? m.body : "(locked)");
            }
    });
    return out;
}

static inline std::string digest(Sim &s, const std::string &pool)
{
    std::string d;
    s.peer->with(pool, [&](Replica &r) {
        for (const std::string &log : r.logs())
            d += r.log_hash(log);
    });
    return d;
}

/* time passes: everyone does what is due */
static inline void run(std::vector<Sim *> all, int rounds, int64_t step = 20000)
{
    for (int i = 0; i < rounds; i++) {
        clock_ms += step;
        for (Sim *s : all)
            if (s->up)
                s->peer->tick();
    }
}

static inline bool in(Sim &s, const std::string &pool, const std::string &id)
{
    bool yes = false;
    s.peer->with(pool, [&](Replica &r) { yes = r.welcome(id); });
    return yes;
}
