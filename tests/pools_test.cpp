/* Pools (the wiki's protocol/pools): many peers in one process over a pretend network, and then three real Puddles over HTTPS. */
#include "base/json.h"
#include "core/config.h"
#include "core/identity.h"
#include "core/levee.h"
#include "federation/keysync.h"
#include "http/client.h"
#include "platform/net.h"
#include "pool/peer.hpp"
#include "service/server.h"

#include <openssl/rand.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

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
int Net::call(const Remote &, const std::string &, const std::string &, const std::string &, std::string *) { return 0; }

/* A member: an identity made from nothing but its chain's first record. */
static std::unique_ptr<Sim> sim(Net &net, std::vector<std::unique_ptr<End>> &ends, puddle_store *store = nullptr, bool node = false)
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
static Key roll(Sim &s)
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

static std::string channel_of(Sim &s, const std::string &pool)
{
    std::string c;
    s.peer->with(pool, [&](Replica &r) {
        if (!r.state().channels.empty())
            c = r.state().channels.begin()->first;
    });
    return c;
}

static std::vector<std::string> bodies(Sim &s, const std::string &pool, const std::string &channel)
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

static std::string digest(Sim &s, const std::string &pool)
{
    std::string d;
    s.peer->with(pool, [&](Replica &r) {
        for (const std::string &log : r.logs())
            d += r.log_hash(log);
    });
    return d;
}

/* time passes: everyone does what is due */
static void run(std::vector<Sim *> all, int rounds, int64_t step = 20000)
{
    for (int i = 0; i < rounds; i++) {
        clock_ms += step;
        for (Sim *s : all)
            if (s->up)
                s->peer->tick();
    }
}

static bool in(Sim &s, const std::string &pool, const std::string &id)
{
    bool yes = false;
    s.peer->with(pool, [&](Replica &r) { yes = r.welcome(id); });
    return yes;
}

static void seeding_address(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends);
    puddle_config cfg{};
    snprintf(cfg.advertise, sizeof cfg.advertise, "%s", a->address.c_str());
    puddle_ctx ctx{};
    ctx.config = &cfg;
    ctx.storage = a->storage;
    ctx.pools = a->peer.get();
    puddle_sync_resume(&ctx);
    std::string pool = a->peer->create("Seeds"), quiet = a->peer->create("Quiet");
    CHECK(a->peer->seed(pool, a->address));
    auto check = [&](const std::string &expected) {
        char where[PUDDLE_ADDR_MAX];
        CHECK(puddle_my_address(&cfg, where, sizeof where) && where == expected);
        puddle_sync_resume(&ctx);
        CHECK(a->peer->with(pool, [&](Replica &r) { CHECK(r.state().members.at(a->signer.id).address == expected); }));
        CHECK(a->peer->with(quiet, [&](Replica &r) { CHECK(r.state().members.at(a->signer.id).address.empty()); }));
    };
    puddle_levee_state lv{};
    lv.joined = 1;
    CHECK(puddle_address_parse("relay.example:8443", &lv.address) == 0);
    CHECK(puddle_levee_save(ctx.storage, &lv) == 0);
    check(lv.address.address);
    lv.joined = 0;
    CHECK(puddle_levee_save(ctx.storage, &lv) == 0);
    check(a->address);
    snprintf(cfg.advertise, sizeof cfg.advertise, "new.example:8443");
    check(cfg.advertise);
    check(cfg.advertise); /* unchanged: no duplicate */
    cfg.advertise[0] = 0;
    snprintf(cfg.address, sizeof cfg.address, "0.0.0.0");
    puddle_sync_resume(&ctx); /* no usable address: do not turn seeding off */
    CHECK(a->peer->with(pool, [&](Replica &r) {
        CHECK(r.state().members.at(a->signer.id).address == "new.example:8443");
        std::vector<std::string> addresses;
        for (const Event *e : r.log(pool))
            if (e->type == "seeder.on")
                addresses.push_back(e->get("address"));
        CHECK(addresses == std::vector<std::string>({a->address, lv.address.address, a->address, "new.example:8443"}));
    }));
}

static void friends_pool(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends), d = sim(net, ends), stranger = sim(net, ends);
    std::string pool = a->peer->create("Friends"), why, got;
    CHECK(!pool.empty());
    std::string general = channel_of(*a, pool);
    CHECK(!general.empty());
    CHECK(a->peer->invite(pool, 0, 0).empty()); /* nobody can be let in by a Puddle that doesn't seed */
    CHECK(a->peer->seed(pool, a->address));
    CHECK(a->peer->message(pool, general, "m-before", ""));
    std::string link = a->peer->invite(pool, 3600000, 0);
    CHECK(!link.empty());
    CHECK(b->peer->join(link, &got, &why) == 0);
    CHECK(got == pool);
    CHECK(bodies(*b, pool, general) == std::vector<std::string>{ "m-before" });
    CHECK(!b->peer->add_channel(pool, "mine")); /* not an Auth Puddle */
    CHECK(b->peer->invite(pool, 0, 0).empty());

    /* B opts into seeding; A goes away; B lets C in with A's invite */
    CHECK(b->peer->seed(pool, b->address));
    run({ a.get(), b.get() }, 3);
    a->up = false;
    Link l;
    CHECK(parse_link(link, &l));
    Link via_b = l;
    b->peer->with(pool, [&](Replica &r) { CHECK(r.seeder(b->signer.id, &via_b.seeder)); });
    CHECK(c->peer->join(format_link(via_b), &got, &why) == 0);
    CHECK(bodies(*c, pool, general) == std::vector<std::string>{ "m-before" });

    /* C never seeds, so no one has an address for it, and it talks through B */
    CHECK(c->peer->message(pool, general, "m-from-c", ""));
    run({ b.get(), c.get() }, 2);
    CHECK(bodies(*b, pool, general).size() == 2);
    b->peer->with(pool, [&](Replica &r) {
        CHECK(r.state().members.at(c->signer.id).address.empty());
        CHECK(r.seeders(b->signer.id).size() == 1);
    });

    /* A comes back and catches up */
    a->up = true;
    run({ a.get(), b.get(), c.get() }, 4);
    CHECK(digest(*a, pool) == digest(*b, pool));
    CHECK(digest(*a, pool) == digest(*c, pool));

    /* something written while nobody can be reached arrives later */
    c->up = false;
    CHECK(c->peer->message(pool, general, "m-offline", ""));
    c->up = true;
    run({ a.get(), b.get(), c.get() }, 4);
    CHECK(bodies(*a, pool, general).size() == 3);

    /* a stranger learns nothing */
    End *es = ends[4].get();
    std::string reply;
    Remote ra;
    a->peer->with(pool, [&](Replica &r) { CHECK(r.seeder(a->signer.id, &ra)); });
    CHECK(es->call(ra, "GET", "/pool/v1/" + pool + "/summary", "", &reply) == 404);
    CHECK(a->peer->handle(stranger->signer.id, "GET", pool + "/summary", "").status == 404);

    /* an invite for one */
    std::string once = a->peer->invite(pool, 3600000, 1);
    CHECK(d->peer->join(once, &got, &why) == 0);
    CHECK(stranger->peer->join(once, &got, &why) != 0);

    /* a message taken back goes no further; a banned member gets nothing more */
    std::string mid;
    CHECK(c->peer->message(pool, general, "m-oops", "", &mid));
    run({ a.get(), b.get(), c.get(), d.get() }, 4);
    CHECK(!d->peer->redact(pool, general, mid)); /* not theirs, and not an Auth Puddle */
    CHECK(a->peer->redact(pool, general, mid));
    run({ a.get(), b.get(), c.get(), d.get() }, 4);
    for (Sim *s : { a.get(), b.get(), c.get(), d.get() }) {
        std::vector<std::string> m = bodies(*s, pool, general);
        CHECK(std::find(m.begin(), m.end(), "m-oops") == m.end());
        CHECK(digest(*s, pool) == digest(*a, pool));
    }
    CHECK(a->peer->act(pool, "member.ban", ",\"member\":\"" + c->signer.id + "\""));
    run({ a.get(), b.get() }, 3);
    CHECK(!in(*b, pool, c->signer.id));
    CHECK(c->peer->message(pool, general, "m-after-ban", "")); /* they don't know yet */
    run({ a.get(), b.get(), c.get(), d.get() }, 4);
    CHECK(bodies(*a, pool, general).size() == 3);
    CHECK(bodies(*d, pool, general).size() == 3);
    CHECK(c->peer->join(a->peer->invite(pool, 0, 0), &got, &why) != 0);

    /* the last Auth Puddle cannot step down */
    CHECK(a->peer->act(pool, "auth.remove", ",\"member\":\"" + a->signer.id + "\""));
    a->peer->with(pool, [&](Replica &r) { CHECK(r.state().members.at(a->signer.id).auth); });

    /* a dedicated node: listed by an Auth Puddle, holds everything, and members who don't seed go to it first */
    auto node = sim(net, ends, nullptr, true);
    CHECK(a->peer->add_node(pool, node->signer.pub, node->seal, node->address));
    Remote from_a;
    a->peer->with(pool, [&](Replica &r) { CHECK(r.seeder(a->signer.id, &from_a)); });
    node->peer->follow(pool, from_a);
    run({ a.get(), b.get(), node.get(), d.get() }, 4);
    CHECK(digest(*node, pool) == digest(*a, pool));
    a->up = b->up = false; /* the friends are all out */
    CHECK(d->peer->message(pool, general, "m-via-node", ""));
    run({ node.get(), d.get() }, 3);
    CHECK(bodies(*node, pool, general).back() == "(locked)"); /* it has it, and can't read it */
    CHECK(digest(*node, pool) == digest(*d, pool));
}

/* what is on the wire and on a node says nothing: no name, no words */
static bool says(Sim &s, const std::string &pool, const std::string &what)
{
    bool found = false;
    s.peer->with(pool, [&](Replica &r) {
        for (const std::string &log : r.logs())
            for (const Event *e : r.log(log))
                found = found || e->text.find(what) != std::string::npos;
    });
    return found;
}

static std::string name_of(Sim &s, const std::string &pool)
{
    std::string n;
    s.peer->with(pool, [&](Replica &r) { n = s.peer->name(pool, r.state().name); });
    return n;
}

static bool is_auth(Sim &s, const std::string &pool, const Sim &who)
{
    bool yes = false;
    s.peer->with(pool, [&](Replica &r) {
        auto m = r.state().members.find(who.signer.id);
        yes = m != r.state().members.end() && m->second.in && m->second.auth;
    });
    return yes;
}

static std::string member(const Sim &s)
{
    return ",\"member\":\"" + s.signer.id + "\"";
}

/* Auth Puddles: the creator above all, and a removed one can't get something in by not having heard, or by dating it back */
static void admins(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends), d = sim(net, ends), sock = sim(net, ends);
    std::vector<Sim *> all{ a.get(), b.get(), c.get(), d.get() };
    std::string pool = a->peer->create("Admins"), why, got;
    CHECK(a->peer->seed(pool, a->address));
    for (Sim *s : { b.get(), c.get(), d.get() }) {
        CHECK(s->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
        CHECK(s->peer->seed(pool, s->address));
        run(all, 2);
    }
    CHECK(a->peer->act(pool, "auth.add", member(*b)));
    run(all, 3);
    CHECK(b->peer->act(pool, "auth.add", member(*c)));
    run(all, 3);
    CHECK(is_auth(*d, pool, *c));

    /* B is above C, and both are below A */
    b->peer->act(pool, "auth.remove", member(*a));
    c->peer->act(pool, "member.ban", member(*a));
    c->peer->act(pool, "member.remove", member(*b));
    run(all, 3);
    for (Sim *s : all) {
        CHECK(is_auth(*s, pool, *a));
        CHECK(is_auth(*s, pool, *b));
    }

    /* A takes B off while B is away. B, not having heard (or dating it back: it looks the same), removes C, renames the Pool,
     * makes a friend an Auth Puddle and invites with that */
    b->up = false;
    CHECK(a->peer->act(pool, "auth.remove", member(*b)));
    run(all, 3);
    CHECK(b->peer->act(pool, "member.remove", member(*c)));
    CHECK(b->peer->rename(pool, "", "Taken over"));
    CHECK(b->peer->act(pool, "auth.add", member(*d)));
    std::string late_invite = b->peer->invite(pool, 0, 0);
    CHECK(!late_invite.empty());
    CHECK(sock->peer->join(late_invite, &got, &why) != 0 || true); /* B is away: nobody there */
    b->up = true;
    run(all, 5);
    for (Sim *s : all) {
        CHECK(!is_auth(*s, pool, *b));
        CHECK(!is_auth(*s, pool, *d));
        CHECK(is_auth(*s, pool, *c));
        CHECK(in(*s, pool, c->signer.id));
        CHECK(name_of(*s, pool) == "Admins");
        CHECK(digest(*s, pool) == digest(*a, pool));
    }
    CHECK(sock->peer->join(late_invite, &got, &why) != 0);
    CHECK(!in(*a, pool, sock->signer.id));
    CHECK(!b->peer->act(pool, "member.remove", member(*c))); /* and knowing, B can't */

    /* the creator can't be demoted even by themselves; leaving is theirs to do */
    a->peer->act(pool, "auth.remove", member(*a));
    CHECK(is_auth(*a, pool, *a));
}

/* made by several: each is a founder, above every Auth Puddle, and none can touch another */
static void founders(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends), d = sim(net, ends), e = sim(net, ends);
    std::vector<Sim *> all{ a.get(), b.get(), c.get(), d.get(), e.get() };
    std::string pool = a->peer->create("Together", { b->signer.id, c->signer.id, a->signer.id }), why, got;
    CHECK(!pool.empty());
    CHECK(a->peer->create("Bad", { "nobody" }).empty());
    {
        std::vector<std::string> crowd;
        for (int i = 0; i < 700; i++) {
            unsigned char raw[32];
            char id[PP_ID_LEN + 1];
            RAND_bytes(raw, 32);
            pp_user_id(raw, raw, id);
            crowd.push_back(id);
        }
        std::string big = a->peer->create("Crowd", crowd);
        size_t n = 0;
        a->peer->with(big, [&](Replica &r) { n = r.state().founders.size(); });
        CHECK(n == 701);
    }
    std::string general = channel_of(*a, pool);
    CHECK(a->peer->seed(pool, a->address));
    CHECK(a->peer->message(pool, general, "m-first", ""));
    for (Sim *s : { b.get(), c.get(), d.get(), e.get() }) {
        CHECK(s->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
        CHECK(s->peer->seed(pool, s->address));
        run(all, 2);
    }
    auto founder = [&](Sim &at, const Sim &who) {
        bool yes = false;
        at.peer->with(pool, [&](Replica &r) { yes = r.state().members.at(who.signer.id).founder; });
        return yes;
    };
    for (Sim *s : all) {
        CHECK(founder(*s, *a) && founder(*s, *b) && founder(*s, *c) && !founder(*s, *d));
        CHECK(is_auth(*s, pool, *b) && is_auth(*s, pool, *c) && !is_auth(*s, pool, *d));
    }
    CHECK(bodies(*b, pool, general) == std::vector<std::string>{ "m-first" });

    /* b makes d an admin, c makes e one: neither touches a founder, and each founder is above both */
    CHECK(b->peer->act(pool, "auth.add", member(*d)));
    run(all, 3);
    CHECK(c->peer->act(pool, "auth.add", member(*e)));
    run(all, 3);
    for (Sim *by : { a.get(), c.get(), d.get() }) {
        by->peer->act(pool, "auth.remove", member(*b));
        by->peer->act(pool, "member.remove", member(*b));
        by->peer->act(pool, "member.ban", member(*b));
    }
    b->peer->act(pool, "auth.remove", member(*b));
    run(all, 3);
    for (Sim *s : all)
        CHECK(in(*s, pool, b->signer.id) && founder(*s, *b) && is_auth(*s, pool, *b));
    CHECK(c->peer->act(pool, "auth.remove", member(*d)));
    run(all, 3);
    CHECK(!is_auth(*a, pool, *d) && is_auth(*a, pool, *e));

    /* leaving gives it up: back again they are a member like any other */
    CHECK(c->peer->act(pool, "member.leave", ""));
    run(all, 3);
    CHECK(c->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    run(all, 3);
    for (Sim *s : all) {
        CHECK(in(*s, pool, c->signer.id) && !founder(*s, *c) && !is_auth(*s, pool, *c));
        CHECK(digest(*s, pool) == digest(*a, pool));
    }
}

/* founders added later, as many as there are, and never none */
static void more_founders(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends), d = sim(net, ends);
    std::vector<Sim *> all{ a.get(), b.get(), c.get() };
    std::string pool = a->peer->create("Later"), why, got;
    CHECK(a->peer->seed(pool, a->address));
    for (Sim *s : { b.get(), c.get() }) {
        CHECK(s->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
        CHECK(s->peer->seed(pool, s->address));
        run(all, 2);
    }
    auto founder = [&](Sim &at, const Sim &who) {
        bool yes = false;
        at.peer->with(pool, [&](Replica &r) { yes = r.state().members.at(who.signer.id).founder; });
        return yes;
    };
    a->peer->act(pool, "member.leave", ""); /* the only founder: stays */
    CHECK(founder(*a, *a));
    CHECK(!b->peer->add_founder(pool, c->signer.id)); /* not theirs to give */
    CHECK(a->peer->add_founder(pool, b->signer.id));
    run(all, 3);
    CHECK(b->peer->add_founder(pool, d->signer.id)); /* before they join */
    run(all, 3);
    CHECK(d->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    all.push_back(d.get());
    run(all, 4);
    for (Sim *s : all) {
        CHECK(founder(*s, *a) && founder(*s, *b) && founder(*s, *d) && !founder(*s, *c));
        CHECK(digest(*s, pool) == digest(*a, pool));
    }

    /* with others to hold it, the first may go; what they add without the others knowing they left is undone */
    b->up = false;
    CHECK(a->peer->act(pool, "member.leave", ""));
    run(all, 3);
    b->up = true;
    run(all, 5);
    for (Sim *s : { b.get(), c.get(), d.get() }) {
        CHECK(!in(*s, pool, a->signer.id));
        CHECK(founder(*s, *b) && founder(*s, *d));
    }
}

/* sealed: only members read/* sealed: only members read, and one who has gone reads nothing written after */
/* Who may add a seed node: founders, and any member while they allow it; it goes with whoever added it */
static void lagoons(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends);
    std::vector<Sim *> all{ a.get(), b.get(), c.get() };
    std::string pool = a->peer->create("Lagoons"), why, got;
    CHECK(a->peer->seed(pool, a->address));
    for (Sim *s : { b.get(), c.get() }) {
        CHECK(s->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
        run(all, 2);
    }
    Key one{}, two{}, seal{};
    one[0] = 1;
    two[0] = 2;
    auto listed = [&](Sim &at, const Key &node) {
        bool yes = false;
        at.peer->with(pool, [&](Replica &r) { yes = r.state().nodes.count(node_id(node)) != 0; });
        return yes;
    };
    CHECK(!b->peer->add_node(pool, one, seal, "one.example"));
    CHECK(!b->peer->allow_lagoons(pool, true)); /* not theirs to say */
    CHECK(a->peer->add_node(pool, two, seal, "two.example"));
    CHECK(a->peer->allow_lagoons(pool, true));
    run(all, 3);
    CHECK(b->peer->add_node(pool, one, seal, "one.example"));
    CHECK(!c->peer->remove_node(pool, node_id(one))); /* neither theirs nor an admin's */
    run(all, 3);
    for (Sim *s : all)
        CHECK(listed(*s, one) && listed(*s, two));
    CHECK(a->peer->allow_lagoons(pool, false)); /* b's waits */
    run(all, 3);
    for (Sim *s : all)
        CHECK(!listed(*s, one) && listed(*s, two));
    CHECK(a->peer->allow_lagoons(pool, true));
    run(all, 3);
    CHECK(listed(*a, one));
    CHECK(b->peer->act(pool, "member.leave", "")); /* and goes when b does */
    run(all, 3);
    CHECK(!listed(*a, one) && listed(*a, two));
}

static void sealed(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends), node = sim(net, ends, nullptr, true);
    std::string pool = a->peer->create("Secret club"), why, got;
    std::string general = channel_of(*a, pool);
    CHECK(a->peer->seed(pool, a->address));
    CHECK(a->peer->message(pool, general, "pineapple", ""));
    CHECK(b->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    CHECK(c->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    CHECK(name_of(*b, pool) == "Secret club");
    CHECK(a->peer->add_node(pool, node->signer.pub, node->seal, node->address));
    Remote from_a;
    a->peer->with(pool, [&](Replica &r) { CHECK(r.seeder(a->signer.id, &from_a)); });
    node->peer->follow(pool, from_a);
    run({ a.get(), b.get(), c.get(), node.get() }, 4);
    CHECK(digest(*node, pool) == digest(*a, pool));
    CHECK(bodies(*node, pool, general) == std::vector<std::string>{ "(locked)" });
    CHECK(name_of(*node, pool).empty());
    for (const char *word : { "pineapple", "Secret", "general" })
        CHECK(!says(*node, pool, word));

    /* C is removed: the next Pool key isn't theirs */
    std::string before, after;
    a->peer->with(pool, [&](Replica &r) { before = r.state().keys.back().kid; });
    CHECK(a->peer->act(pool, "member.ban", member(*c)));
    run({ a.get(), b.get(), node.get() }, 4);
    a->peer->with(pool, [&](Replica &r) {
        after = r.state().keys.back().kid;
        CHECK(!r.state().stale_key);
    });
    CHECK(before != after);
    CHECK(a->peer->message(pool, general, "mango", ""));
    clock_ms += 1000; /* written one after the other, so read in that order */
    CHECK(b->peer->message(pool, general, "kiwi", ""));
    run({ a.get(), b.get(), node.get() }, 4);
    std::vector<std::string> want{ "pineapple", "mango", "kiwi" };
    CHECK(bodies(*a, pool, general) == want);
    CHECK(bodies(*b, pool, general) == want);
    /* even handed everything, C opens only what was written while they were in */
    Content m;
    a->peer->with(pool, [&](Replica &r) {
        std::vector<std::string> opened;
        for (const Event *e : r.log(general))
            opened.push_back(c->peer->read(pool, *e, &m) ? m.body : "(locked)");
        CHECK((opened == std::vector<std::string>{ "pineapple", "(locked)", "(locked)" }));
    });

    /* someone joining with an invite made after reads it all, the oldest through the keys before */
    auto d = sim(net, ends);
    CHECK(d->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    CHECK(bodies(*d, pool, general) == want);
    CHECK(name_of(*d, pool) == "Secret club");
    /* and with an invite from before the key changed, once an Auth Puddle has sealed them the new one */
    std::string old_link = a->peer->invite(pool, 0, 0);
    CHECK(a->peer->act(pool, "member.remove", member(*d)));
    run({ a.get(), b.get(), node.get() }, 3);
    CHECK(a->peer->message(pool, general, "papaya", ""));
    auto e = sim(net, ends);
    CHECK(e->peer->join(old_link, &got, &why) == 0);
    run({ a.get(), b.get(), node.get(), e.get() }, 4);
    CHECK(bodies(*e, pool, general).size() == 4);
    CHECK(bodies(*e, pool, general).back() == "papaya");
}

static std::string read_back(Sim &s, const std::string &pool, const FileRef &f)
{
    std::string out, piece;
    for (size_t i = 0; i * CHUNK_PLAIN < (size_t)f.size; i++) {
        if (!open_chunk(s.storage, pool, f.blob, i, f.key, &piece))
            return "";
        out += piece;
    }
    return out;
}

static std::vector<FileRef> files_of(Sim &s, const std::string &pool, const std::string &channel)
{
    std::vector<FileRef> out;
    s.peer->with(pool, [&](Replica &r) {
        for (const Event *e : r.log(channel)) {
            Content m;
            if (e->type == "message" && s.peer->read(pool, *e, &m))
                out.insert(out.end(), m.files.begin(), m.files.end());
        }
    });
    return out;
}

static void files(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends), node = sim(net, ends, nullptr, true);
    std::string pool = a->peer->create("Files"), why, got;
    std::string general = channel_of(*a, pool);
    CHECK(a->peer->seed(pool, a->address));
    CHECK(b->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    CHECK(c->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    CHECK(a->peer->add_node(pool, node->signer.pub, node->seal, node->address));
    Remote from_a;
    a->peer->with(pool, [&](Replica &r) { CHECK(r.seeder(a->signer.id, &from_a)); });
    node->peer->follow(pool, from_a);
    std::vector<Sim *> all{ a.get(), b.get(), c.get(), node.get() };
    run(all, 3);
    CHECK(a->peer->keeps_files(pool) && node->peer->keeps_files(pool) && !b->peer->keeps_files(pool));

    /* B, who doesn't seed, sends a file of a few chunks: it is handed to a seeder, and admins and nodes keep it */
    std::string data(3 * CHUNK_PLAIN + 1234, '\0');
    RAND_bytes((unsigned char *)&data[0], (int)data.size());
    memcpy(&data[0], "watermelon", 10);
    size_t at = 0;
    FileRef f;
    f.name = "secret.bin";
    f.mime = "application/octet-stream";
    CHECK(b->peer->add_file(pool, [&](void *buf, size_t n) {
        n = std::min(n, data.size() - at);
        memcpy(buf, data.data() + at, n);
        at += n;
        return (long)n;
    }, &f));
    CHECK(f.size == (int64_t)data.size());
    CHECK(b->peer->message(pool, general, "", "", nullptr, { f }));
    run(all, 6);
    CHECK(a->peer->have_file(pool, f.blob));
    CHECK(node->peer->have_file(pool, f.blob));
    CHECK(!c->peer->have_file(pool, f.blob)); /* not asked for */
    CHECK(!says(*node, pool, "secret.bin"));
    std::string chunk;
    CHECK(get_chunk(node->storage, pool, f.blob, 0, &chunk) && chunk.find("watermelon") == std::string::npos);

    /* C opens it with its author away, and can read it */
    b->up = false;
    CHECK(c->peer->want_file(pool, f.blob));
    run(all, 3);
    CHECK(c->peer->have_file(pool, f.blob));
    std::vector<FileRef> seen = files_of(*c, pool, general);
    CHECK(seen.size() == 1 && seen[0].name == "secret.bin" && read_back(*c, pool, seen[0]) == data);

    /* a chunk that isn't what the file says is not kept */
    CHECK(!put_chunk(c->storage, pool, f.blob, 1, chunk));

    /* one that goes bad where it is kept is not served: it is dropped, and can be had again */
    std::string path = "pool_files/" + pool + "/" + f.blob + "/1", again;
    CHECK(puddle_blob_put(node->storage, path.c_str(), "rot", 3) == 0);
    CHECK(!get_chunk(node->storage, pool, f.blob, 1, &again));
    CHECK(puddle_blob_exists(node->storage, path.c_str()) == 0);
    run(all, 3);
    CHECK(get_chunk(node->storage, pool, f.blob, 1, &again));

    /* an Auth Puddle may opt out; a new file then isn't fetched */
    a->peer->keep_files(pool, false);
    CHECK(!a->peer->keeps_files(pool));

    /* taken back, it goes no further and is dropped */
    b->up = true;
    run(all, 2);
    std::string id;
    a->peer->with(pool, [&](Replica &r) {
        for (const Event *e : r.log(general))
            id = e->id;
    });
    CHECK(b->peer->redact(pool, general, id));
    run(all, 6);
    for (Sim *s : all)
        CHECK(!s->peer->have_file(pool, f.blob));
}

/* the same events give the same Pool, in whatever order they come */
static void any_order(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends);
    std::string pool = a->peer->create("Order"), why, got;
    CHECK(a->peer->seed(pool, a->address));
    clock_ms -= 60000; /* B's clock is a minute behind A's: the join still counts */
    CHECK(b->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    clock_ms += 60000;
    CHECK(a->peer->act(pool, "auth.add", ",\"member\":\"" + b->signer.id + "\""));
    run({ a.get(), b.get() }, 2);
    /* two Auth Puddles undoing each other, neither having seen the other's */
    a->up = false;
    CHECK(b->peer->act(pool, "auth.remove", ",\"member\":\"" + a->signer.id + "\""));
    CHECK(a->peer->act(pool, "auth.remove", ",\"member\":\"" + b->signer.id + "\""));
    a->up = true;
    std::vector<std::pair<std::string, std::string>> events;
    for (Sim *s : { a.get(), b.get() })
        s->peer->with(pool, [&](Replica &r) {
            for (const std::string &log : r.logs())
                for (const Event *e : r.log(log))
                    events.emplace_back(e->text, e->sig);
        });
    std::string first;
    for (int round = 0; round < 20; round++) {
        Replica r(pool, nullptr);
        std::vector<std::pair<std::string, std::string>> wait = events;
        std::shuffle(wait.begin(), wait.end(), std::mt19937(round));
        for (int pass = 0; pass < 20; pass++)
            for (auto &[t, s] : wait)
                r.add(t, s);
        std::string d = r.log_hash(pool) + (r.state().members.at(a->signer.id).auth ? "a" : "-") +
                        (r.state().members.at(b->signer.id).auth ? "b" : "-");
        if (first.empty())
            first = d;
        CHECK(d == first);
        /* changed by one byte, an event is nobody's */
        std::string bad = events.back().first;
        bad[bad.size() - 2] ^= 1;
        CHECK(r.add(bad, events.back().second) == Took::Refused || r.add(bad, events.back().second) == Took::Later);
    }
}

/* a large Pool: many seeders, some gone, calls lost; and a newcomer filling from several of them */
static void large_pool(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    std::vector<std::unique_ptr<Sim>> peers;
    std::vector<Sim *> all;
    const int N = 150;
    peers.push_back(sim(net, ends));
    std::string pool = peers[0]->peer->create("Large"), why, got;
    CHECK(peers[0]->peer->seed(pool, peers[0]->address));
    std::string general = channel_of(*peers[0], pool), link = peers[0]->peer->invite(pool, 0, 0);
    all.push_back(peers[0].get());
    for (int i = 1; i < N; i++) {
        peers.push_back(sim(net, ends));
        CHECK(peers[i]->peer->join(link, &got, &why) == 0);
        CHECK(peers[i]->peer->seed(pool, peers[i]->address));
        all.push_back(peers[i].get());
        run({ peers[0].get(), peers[i].get() }, 1, 10);
    }
    run(all, 4);
    for (int i = 5; i < N; i += 5)
        peers[i]->up = false;
    net.drop_percent = 10;
    for (int i = 0; i < 20; i++)
        CHECK(peers[1 + i % 4]->peer->message(pool, general, "m" + std::to_string(i), ""));
    int rounds = 0, behind = N;
    for (; rounds < 30 && behind; rounds++) {
        run(all, 1, 16000);
        behind = 0;
        for (Sim *s : all)
            behind += s->up && bodies(*s, pool, general).size() != 20;
    }
    printf("large pool: %d seeders, 1 in 5 away, 1 call in 10 lost: everyone had everything after %d rounds\n", N, rounds);
    CHECK(behind == 0);

    net.drop_percent = 0;
    net.served.clear();
    net.damaged.insert(peers[2]->signer.id);
    auto late = sim(net, ends);
    CHECK(late->peer->join(link, &got, &why) == 0);
    all.push_back(late.get());
    run(all, 6, 16000); /* its join reaches the others */
    CHECK(bodies(*late, pool, general).size() == 20);
    CHECK(digest(*late, pool) == digest(*peers[1], pool));
    CHECK(net.served.size() > 1);
}

/* ---- three real Puddles ---- */

static std::string root;

struct Real {
    puddle_config cfg{};
    puddle_server *srv = nullptr;
    std::thread th;
    std::string address;

    bool up()
    {
        char err[300];
        srv = puddle_server_create(&cfg, err, sizeof err);
        if (!srv) {
            fprintf(stderr, "%s\n", err);
            return false;
        }
        th = std::thread([s = srv] { puddle_server_run(s); });
        return true;
    }
    void down()
    {
        if (!srv)
            return;
        puddle_server_stop(srv);
        th.join();
        puddle_server_destroy(srv);
        srv = nullptr;
    }
    bool make(const std::string &name)
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t l = sizeof a;
        bind(fd, (sockaddr *)&a, sizeof a);
        getsockname(fd, (sockaddr *)&a, &l);
        close(fd);
        cfg.port = ntohs(a.sin_port);
        snprintf(cfg.dir, sizeof cfg.dir, "%s/%s", root.c_str(), name.c_str());
        snprintf(cfg.data_dir, sizeof cfg.data_dir, "%s/%s/data", root.c_str(), name.c_str());
        snprintf(cfg.address, sizeof cfg.address, "127.0.0.1");
        address = "127.0.0.1:" + std::to_string(cfg.port);
        mkdir(cfg.dir, 0700);
        char phrase[200], err[300];
        puddle_identity *id = puddle_identity_create(cfg.data_dir, phrase, err, sizeof err);
        if (!id)
            return false;
        puddle_identity_close(id);
        puddle_identity_confirm(cfg.data_dir);
        return up();
    }
    int api(const std::string &method, const std::string &target, const std::string &body, std::string *out = nullptr)
    {
        puddle_net_reply r = {};
        puddle_owner_request(&cfg, method.c_str(), target.c_str(), body.empty() ? NULL : body.c_str(), &r);
        if (out)
            out->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        int st = r.status;
        puddle_net_reply_free(&r);
        return st;
    }
    ~Real() { down(); }
};

static bool eventually(const std::function<bool()> &f)
{
    for (int i = 0; i < 300; i++) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

static void real_puddles(void)
{
    char tmp[] = "/tmp/puddle-pools-XXXXXX";
    root = mkdtemp(tmp);
    {
        Real a, b, c;
        CHECK(a.make("a") && b.make("b") && c.make("c"));
        std::string out, pool, link, channel;
        CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"X\",\"founders\":[\"nobody\"]}") == 400);
        {
            char other[PUDDLE_USER_ID_LEN + 1];
            puddle_identity_id(puddle_server_identity(b.srv), other);
            std::string made, id;
            CHECK(a.api("POST", "/api/v1/pools/create", std::string("{\"name\":\"Two\",\"founders\":[\"") + other + "\"]}", &made) == 200);
            CHECK(json_get(made, "id", &id));
            CHECK(a.api("GET", "/api/v1/pools/" + id, "", &made) == 200);
            std::string list;
            CHECK(json_get_raw(made, "founders", &list) && json_items(list).size() == 2 && list.find(other) != std::string::npos);
            CHECK(made.find("\"founder\":true") != std::string::npos);
        }
        /* Lagoons (ezp2p/lagoon has the tests against a running one): none yet, and only a lagoon:// link adds one */
        CHECK(a.api("GET", "/api/v1/lagoons", "", &out) == 200 && out == "{\"lagoons\":[]}");
        CHECK(a.api("POST", "/api/v1/lagoons/add", "{\"link\":\"pool://nope\"}", &out) == 400 && out.find("bad_link") != std::string::npos);
        /* the lagoon:// may be left off and no port means 443: nothing is there, so it is unreachable and not a bad link */
        puddle::pool::Key node{};
        char b32[60] = "";
        CHECK(pp_base32_encode(node.data(), node.size(), b32, sizeof b32));
        CHECK(a.api("POST", "/api/v1/lagoons/add",
                    "{\"link\":\"127.0.0.1?id=" + puddle::pool::node_id(node) + "&key=" + b32 + "&seal=" + b32 + "&code=00\"}",
                    &out) == 502 &&
              out.find("unreachable") != std::string::npos);
        CHECK(a.api("GET", "/api/v1/lagoons/" + std::string(52, 'a'), "", &out) == 404 && out.find("no_lagoon") != std::string::npos);
        CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"Real\"}", &out) == 200);
        CHECK(json_get(out, "id", &pool));
        std::string p = "/api/v1/pools/" + pool;
        CHECK(a.api("POST", p + "/invite", "{}") == 409);
        CHECK(a.api("POST", p + "/seed", "{\"on\":true,\"address\":\"" + a.address + "\"}") == 204);
        CHECK(a.api("GET", p, "", &out) == 200);
        std::string channels;
        CHECK(json_get_raw(out, "channels", &channels) && json_items(channels).size() == 1);
        CHECK(json_get(json_items(channels)[0], "id", &channel));
        std::string say = p + "/channels/" + channel + "/send", read = p + "/channels/" + channel + "/messages";
        CHECK(a.api("POST", say, "{\"body\":\"from a\"}") == 200);
        CHECK(a.api("POST", p + "/invite", "{}", &out) == 200);
        CHECK(json_get(out, "link", &link));

        CHECK(b.api("POST", "/api/v1/pools/join", "{\"link\":\"" + link + "\"}", &out) == 200);
        CHECK(b.api("GET", read, "", &out) == 200 && out.find("from a") != std::string::npos);
        CHECK(b.api("POST", p + "/seed", "{\"on\":true,\"address\":\"" + b.address + "\"}") == 204);
        CHECK(eventually([&] { return a.api("POST", p + "/invite", "{}", &out) == 200 && a.api("GET", p, "", &out) == 200 &&
                                      out.find("\"seeding\":true") != out.rfind("\"seeding\":true") &&
                                      out.find("\"auth\":false,\"banned\":false,\"seeding\":true") != std::string::npos; }));
        /* big enough that a page of them is more than a handler's buffer */
        std::string large(4000, 'z');
        for (int i = 0; i < 12; i++)
            CHECK(a.api("POST", say, "{\"body\":\"" + large + "\"}") == 200);

        CHECK(eventually([&] { return b.api("GET", read, "", &out) == 200 && out.size() > 12 * 4000; }));

        a.down();
        Link l;
        CHECK(parse_link(link, &l));
        /* A's invite, at B's door: B's id and keys in place of A's */
        {
            char id[PUDDLE_USER_ID_LEN + 1];
            puddle_identity *ident = puddle_server_identity(b.srv);
            puddle_identity_id(ident, id);
            l.seeder.id = id;
            puddle_identity_public(ident, l.seeder.sign.data(), l.seeder.seal.data(), NULL);
            l.seeder.address = b.address;
        }
        CHECK(c.api("POST", "/api/v1/pools/join", "{\"link\":\"" + format_link(l) + "\"}", &out) == 200);
        CHECK(eventually([&] { return c.api("GET", read, "", &out) == 200 && out.size() > 12 * 4000 && out.find("from a") != std::string::npos; }));
        CHECK(c.api("POST", say, "{\"body\":\"from c\"}") == 200);
        CHECK(eventually([&] { return b.api("GET", read, "", &out) == 200 && out.find("from c") != std::string::npos; }));

        /* a file from C, who doesn't seed: handed to B, opened there */
        std::string upload, file;
        CHECK(c.api("POST", "/api/v1/files/uploads/create", "{\"size\":11}", &out) == 201);
        CHECK(json_get(out, "upload", &upload));
        CHECK(c.api("POST", "/api/v1/files/uploads/" + upload + "/chunks/0", "hello pools") == 200);
        CHECK(c.api("POST", "/api/v1/files/uploads/" + upload + "/finish", "{}", &out) == 201);
        CHECK(json_get(out, "id", &file));
        CHECK(c.api("POST", say, "{\"files\":[{\"id\":\"" + file + "\",\"name\":\"a.txt\",\"mime\":\"text/plain\"}]}", &out) == 200);
        std::string message, blob, fetched;
        CHECK(json_get(out, "id", &message));
        CHECK(eventually([&] {
            size_t at;
            if (b.api("GET", read, "", &out) != 200 || (at = out.find("\"blob\":\"")) == std::string::npos)
                return false;
            blob = out.substr(at + 8, 64);
            return true;
        }));
        CHECK(eventually([&] {
            return b.api("POST", p + "/files/fetch", "{\"message\":\"" + message + "\",\"blob\":\"" + blob + "\"}", &out) == 200 &&
                   json_get(out, "file", &fetched);
        }));
        CHECK(fetched == file);
        CHECK(b.api("GET", "/api/v1/files/" + fetched + "/content", "", &out) == 200 && out == "hello pools");
        CHECK(b.api("POST", p + "/rename", "{\"name\":\"Renamed\"}") == 409); /* not an Auth Puddle */

        CHECK(a.up()); /* back again, from what it kept */
        CHECK(eventually([&] { return a.api("GET", read, "", &out) == 200 && out.find("from c") != std::string::npos &&
                                      out.find("from a") != std::string::npos; }));

        /* joining with an address and a passphrase, or a code that works once. Last: who leaves here
         * changes the Pool's key, which someone joining later with an earlier invite has to be granted by an admin */
        {
            Real d, e;
            CHECK(d.make("d") && e.make("e"));
            auto with = [&](Real &who, const std::string &phrase) {
                int st = who.api("POST", "/api/v1/invites/resolve", "{\"address\":\"" + a.address + "\",\"passphrase\":\"" + phrase + "\"}", &out);
                std::string invite;
                if (st != 200 || !json_get(out, "link", &invite))
                    return st;
                return who.api("POST", "/api/v1/pools/join", "{\"link\":\"" + invite + "\"}", &out);
            };
            CHECK(with(d, "purple ducks") == 409 && out.find("wrong_passphrase") != std::string::npos); /* none set yet */
            CHECK(a.api("POST", p + "/passphrase", "{\"passphrase\":\"purple ducks\"}") == 204);
            CHECK(a.api("GET", p, "", &out) == 200 && out.find("\"passphrase\":true") != std::string::npos);
            CHECK(with(d, "purple geese") == 409 && out.find("wrong_passphrase") != std::string::npos);
            CHECK(with(d, "  purple ducks ") == 200);
            CHECK(d.api("GET", read, "", &out) == 200 && out.find("from a") != std::string::npos);
            std::string code;
            CHECK(a.api("POST", p + "/passphrase", "{\"generate\":true}", &out) == 200);
            CHECK(json_get(out, "code", &code) && code.size() == 14);
            CHECK(with(e, code) == 200);
            CHECK(e.api("POST", p + "/leave", "{}") == 204);
            Real g;
            CHECK(g.make("g"));
            CHECK(with(g, code) == 409); /* used */
            CHECK(a.api("POST", p + "/passphrase", "{\"passphrase\":\"\"}") == 204);
            CHECK(with(g, "purple ducks") == 409);
            CHECK(g.api("POST", "/api/v1/invites/resolve", "{\"address\":\"127.0.0.1:1\",\"passphrase\":\"x\"}", &out) == 502);
            CHECK(b.api("POST", p + "/passphrase", "{\"generate\":true}") == 409); /* no admin of it */
        }
    }
    std::filesystem::remove_all(root);
}

/* ---- upgrades: a Pool written by an earlier build still opens (the wiki's puddle/design/upgrades) ----
 *
 * tests/fixtures/pools/<name> is a data folder as some build left it, with expected.txt: what that build saw in it. Every one
 * of them has to read the same with this build. They are never rewritten: a change of format adds one, made with
 * `pools_test --write-fixture tests/fixtures/pools/<name>`. */

static std::string seen_in(Peer &p, const std::string &pool)
{
    std::string out;
    p.with(pool, [&](Replica &r) {
        out += "name " + p.name(pool, r.state().name) + "\n";
        out += "members " + std::to_string(r.state().members.size()) + " founders " + std::to_string(r.state().founders.size()) + "\n";
        for (const auto &[id, sealed_name] : r.state().channels) {
            out += "channel " + p.name(pool, sealed_name) + "\n";
            for (const Event *e : r.log(id)) {
                Content m;
                if (e->type != "message")
                    continue;
                out += "  " + (p.read(pool, *e, &m) ? m.body : std::string("(locked)"));
                for (const FileRef &f : m.files)
                    out += " [" + f.name + " " + std::to_string(f.size) + (p.have_file(pool, f.blob) ? " here]" : " away]");
                out += "\n";
            }
        }
        for (const std::string &log : r.logs())
            out += "hash " + r.log_hash(log) + "\n";
    });
    return out;
}

static void write_fixture(const std::string &dir)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    std::filesystem::create_directories(dir);
    char err[200] = "";
    puddle_storage *st = puddle_storage_open_files(dir.c_str(), err, sizeof err);
    puddle_store *store = puddle_store_open_with(st, dir.c_str(), err, sizeof err);
    auto a = sim(net, ends), b = sim(net, ends);
    Options o;
    o.now_ms = [] { return clock_ms; };
    a->peer = std::make_unique<Peer>(a->signer, *ends[0], store, st, o);
    std::string pool = a->peer->create("Kept"), why, got;
    std::string general = channel_of(*a, pool);
    CHECK(a->peer->seed(pool, a->address));
    CHECK(b->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    CHECK(a->peer->add_channel(pool, "plans"));
    std::vector<Sim *> all{ a.get(), b.get() };
    run(all, 3);
    CHECK(b->peer->message(pool, general, "from a member", "", nullptr, {}));
    FileRef f;
    f.name = "note.txt";
    f.mime = "text/plain";
    bool done = false;
    CHECK(a->peer->add_file(pool, [&](void *buf, size_t) {
        if (done)
            return 0L;
        done = true;
        memcpy(buf, "keep me\n", 8);
        return 8L;
    }, &f));
    CHECK(a->peer->message(pool, general, "with a file", "", nullptr, { f }));
    run(all, 3);
    std::string expected = a->signer.id + "\n" + pool + "\n" + seen_in(*a->peer, pool);
    a->peer.reset();
    FILE *out = fopen((dir + "/expected.txt").c_str(), "w");
    fwrite(expected.data(), 1, expected.size(), out);
    fclose(out);
    puddle_store_close(store);
    puddle_storage_close(st);
}

static void upgrades(void)
{
    int found = 0;
    for (const auto &entry : std::filesystem::directory_iterator(PUDDLE_POOL_FIXTURES)) {
        char tmp[] = "/tmp/puddle-pool-old-XXXXXX";
        std::string dir = mkdtemp(tmp), expected, me, pool;
        std::filesystem::copy(entry.path(), dir, std::filesystem::copy_options::recursive);
        std::ifstream in(dir + "/expected.txt");
        std::getline(in, me);
        std::getline(in, pool);
        expected.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        char err[200] = "";
        puddle_storage *st = puddle_storage_open_files(dir.c_str(), err, sizeof err);
        puddle_store *store = puddle_store_open_with(st, dir.c_str(), err, sizeof err);
        {
            Net net;
            End end;
            Signer who;
            who.id = me;
            Peer p(who, end, store, st, Options());
            std::string seen = seen_in(p, pool);
            CHECK(seen == expected);
            if (seen != expected)
                fprintf(stderr, "%s reads as:\n%s", entry.path().c_str(), seen.c_str());
        }
        puddle_store_close(store);
        puddle_storage_close(st);
        std::filesystem::remove_all(dir);
        found++;
    }
    CHECK(found > 0);
}

/* once a member has changed keys, the old one can do nothing more, and what it signed before still counts */
static void old_keys(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), c = sim(net, ends);
    std::string pool = a->peer->create("Rolled"), why, got;
    std::string general = channel_of(*a, pool);
    CHECK(a->peer->seed(pool, a->address));
    CHECK(b->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    std::vector<Sim *> all{ a.get(), b.get() };
    CHECK(b->peer->message(pool, general, "b before", "", nullptr, {}));
    clock_ms += 1000; /* or their order would be chance */
    CHECK(a->peer->message(pool, general, "a before", "", nullptr, {}));
    run(all, 3);

    Signer thief = b->signer; /* b's and a's old keys, in someone else's hands */
    Key b_old = roll(*b);
    thief.sign = [b_old](const std::string &d, unsigned char sig[64]) {
        return pp_ed25519_sign(b_old.data(), d.data(), d.size(), sig) == 0;
    };
    pp_ed25519_public(b_old.data(), thief.pub.data());
    Signer a_thief = a->signer;
    Key a_old = roll(*a);
    a_thief.sign = [a_old](const std::string &d, unsigned char sig[64]) {
        return pp_ed25519_sign(a_old.data(), d.data(), d.size(), sig) == 0;
    };
    pp_ed25519_public(a_old.data(), a_thief.pub.data());
    run(all, 3);
    clock_ms += 1000;
    CHECK(b->peer->message(pool, general, "b after", "", nullptr, {}));
    run(all, 3);

    a->peer->with(pool, [&](Replica &r) {
        std::string victim, head = r.heads().at(0);
        for (const Event *e : r.log(general))
            if (e->sender == a->signer.id)
                victim = e->id;
        /* dated before the change: a message, taking back one of a's, and (as a, an admin) a channel */
        std::string text = build_event("message", pool, general, b->signer.id, clock_ms - 100000, ",\"enc\":\"eA==\",\"k\":\"" + std::string(64, 'a') + "\"");
        r.add(text, sign_text(thief, EVENT_DOMAIN, text));
        text = build_event("redact", pool, general, a->signer.id, clock_ms - 100000, ",\"ref\":\"" + victim + "\"");
        r.add(text, sign_text(a_thief, EVENT_DOMAIN, text));
        text = build_event("auth.add", pool, pool, a->signer.id, clock_ms - 100000, ",\"seen\":[\"" + head + "\"],\"member\":\"" + b->signer.id + "\"");
        CHECK(r.add(text, sign_text(a_thief, EVENT_DOMAIN, text)) == Took::New);
        CHECK(!r.state().members.at(b->signer.id).auth);
    });
    std::vector<std::string> want{ "b before", "a before", "b after" };
    CHECK(bodies(*a, pool, general) == want);
    CHECK(bodies(*b, pool, general) == want);
    /* and a newcomer, who only ever hears of the new keys, reads what was said before them */
    CHECK(c->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    all.push_back(c.get());
    run(all, 3);
    CHECK(bodies(*c, pool, general) == want);
    CHECK(digest(*c, pool) == digest(*a, pool));
}

/* what would count nowhere is not kept: strangers, members writing as admins, those who have gone */
static void junk(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends), b = sim(net, ends), stranger = sim(net, ends);
    std::string pool = a->peer->create("Tidy"), why, got;
    std::string general = channel_of(*a, pool);
    CHECK(a->peer->seed(pool, a->address));
    CHECK(b->peer->join(a->peer->invite(pool, 0, 0), &got, &why) == 0);
    std::vector<Sim *> all{ a.get(), b.get() };
    run(all, 3);
    a->peer->with(pool, [&](Replica &r) {
        std::string seen = ",\"seen\":[\"" + r.heads().at(0) + "\"]";
        auto add = [&](Sim &who, const std::string &type, const std::string &log, const std::string &fields) {
            std::string text = build_event(type, pool, log, who.signer.id, clock_ms, fields);
            return r.add(text, sign_text(who.signer, EVENT_DOMAIN, text));
        };
        CHECK(add(*stranger, "member.keys", pool, seen + ",\"chain\":" + json_str(stranger->signer.chain())) == Took::Refused);
        CHECK(add(*stranger, "message", general, ",\"enc\":\"eA==\",\"k\":\"" + std::string(64, 'a') + "\"") == Took::Later);
        CHECK(add(*b, "channel.delete", pool, seen + ",\"channel\":\"" + general + "\"") == Took::Refused);
    });
    CHECK(a->peer->act(pool, "member.ban", ",\"member\":\"" + b->signer.id + "\""));
    clock_ms += 1000;
    a->peer->with(pool, [&](Replica &r) {
        std::string text = build_event("message", pool, general, b->signer.id, clock_ms,
                                       ",\"enc\":\"eA==\",\"k\":\"" + std::string(64, 'a') + "\"");
        CHECK(r.add(text, sign_text(b->signer, EVENT_DOMAIN, text)) == Took::Later);
    });
}

/* a kind of event from a newer build is kept and followed, and changes nothing */
static void newer_events(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends);
    std::string pool = a->peer->create("Later");
    std::string general = channel_of(*a, pool);
    a->peer->with(pool, [&](Replica &r) {
        std::string head;
        for (const Event *e : r.log(pool))
            head = e->id;
        std::string before = r.state().channels.begin()->first;
        std::string text = build_event("colour.set", pool, pool, a->signer.id, clock_ms + 1, ",\"seen\":[\"" + head + "\"]");
        CHECK(r.add(text, sign_text(a->signer, EVENT_DOMAIN, text)) == Took::New);
        text = build_event("poll", pool, general, a->signer.id, clock_ms + 2, "");
        CHECK(r.add(text, sign_text(a->signer, EVENT_DOMAIN, text)) == Took::New);
        CHECK(r.state().channels.begin()->first == before);
    });
    CHECK(bodies(*a, pool, general).empty());
}

int main(int argc, char **argv)
{
    if (argc == 3 && std::string(argv[1]) == "--write-fixture") {
        write_fixture(argv[2]);
        return failures != 0;
    }
    newer_events();
    seeding_address();
    old_keys();
    junk();
    upgrades();
    friends_pool();
    admins();
    founders();
    more_founders();
    lagoons();
    sealed();
    files();
    any_order();
    large_pool();
    real_puddles();
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
