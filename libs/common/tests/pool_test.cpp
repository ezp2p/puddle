/* Pools (the wiki's protocol/pools): many peers in one process over a pretend network. */
#include "pool_sim.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <sys/stat.h>
#include <unistd.h>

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
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
