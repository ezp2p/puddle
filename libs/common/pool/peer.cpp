#include "pool/peer.hpp"

#include "pool/crypt.hpp"

#include "base/log.h"
#include "platform/clock.h"

#include <algorithm>
#include <thread>

namespace puddle::pool {

static constexpr int64_t DAY_MS = 86400000;
static constexpr int64_t AHEAD_MS = 5 * 60 * 1000; /* how far in the future an event may be stamped */
static constexpr size_t HAVE_PREFIX = 16;          /* hex digits of an id that stand for it in a pull */
static constexpr size_t PUSH_MAX = 100;
static const char *const COLLECTION = "pools";
/* The version of a Pool's record, below. Raise it when the record changes shape, read every older one (the wiki's
 * puddle/design/upgrades), and add a fixture to tests/fixtures/pools. */
static const int64_t RECORD_VERSION = 1;

using Lock = std::lock_guard<std::recursive_mutex>;

static std::string item(const Event &e)
{
    return "{\"event\":" + e.text + ",\"sig\":" + json_str(e.sig) + "}";
}

static std::string key_json(const Key &k)
{
    return "\"" + b64(k.data(), 32) + "\"";
}

static std::string heads_json(Replica &r)
{
    std::string out;
    for (const std::string &id : r.heads())
        out += (out.empty() ? "[\"" : ",\"") + id + "\"";
    return out.empty() ? "[]" : out + "]";
}

/* {"name":..} sealed for where it will stand, as the fields of the event that carries it */
static std::string sealed_fields(const Key &key, const std::string &context, const std::string &plain)
{
    std::string enc = seal_text(key, context, plain);
    return enc.empty() ? "" : ",\"k\":\"" + key_id(key) + "\",\"enc\":\"" + enc + "\"";
}

static std::string remote_json(const Remote &r)
{
    return "{\"id\":" + json_str(r.id) + ",\"address\":" + json_str(r.address) + ",\"sign\":" + key_json(r.sign) +
           ",\"seal\":" + key_json(r.seal) + "}";
}

static bool remote_parse(const std::string &s, Remote *r)
{
    std::string sign, seal;
    return json_get(s, "id", &r->id) && json_get(s, "address", &r->address) && json_get(s, "sign", &sign) &&
           json_get(s, "seal", &seal) && unb64_key(sign, &r->sign) && unb64_key(seal, &r->seal);
}

struct Keep {
    puddle_store *store;
    puddle_storage *storage;
};

Peer::Peer(Signer me, Transport &net, puddle_store *store, puddle_storage *storage, Options opt)
    : me_(std::move(me)), net_(net), store_(store), storage_(storage), opt_(std::move(opt)), rng_(std::random_device{}())
{
    if (!storage_)
        return;
    puddle_record_each(
        storage_, COLLECTION,
        [](void *user, const char *key, const char *data, size_t len) {
            Peer *p = (Peer *)user;
            std::string rec(data, len), boot;
            if (!pp_id_valid(key))
                return 0;
            int64_t v = 1; /* records from before there was a number are version 1 */
            json_get_int(rec, "v", &v);
            if (v > RECORD_VERSION) { /* left as it is, for the newer Puddle that wrote it */
                puddle_log(PUDDLE_LOG_WARN, "pool %.12s: kept by a newer Puddle than this one; update to see it", key);
                return 0;
            }
            Held &h = p->pools_[key];
            h.replica = std::make_unique<Replica>(key, p->store_);
            if (json_get_raw(rec, "seeders", &boot))
                for (const std::string &s : json_items(boot)) {
                    Remote r;
                    if (remote_parse(s, &r))
                        h.boot.push_back(r);
                }
            std::string list;
            if (json_get_raw(rec, "keys", &list))
                for (const std::string &s : json_items(list)) {
                    Key k;
                    if (s.size() > 2 && unb64_key(s.substr(1, s.size() - 2), &k))
                        h.keys[key_id(k)] = k;
                }
            if (json_get_raw(rec, "give", &list))
                for (const std::string &s : json_items(list))
                    if (s.size() == 66)
                        h.give.insert(s.substr(1, 64));
            int64_t keep = -1;
            if (json_get_int(rec, "keep", &keep))
                h.keep = (int)keep;
            return 0;
        },
        this);
}

void Peer::save(const std::string &pool)
{
    Held *h = held(pool);
    if (!h || !storage_)
        return;
    std::string rec = "{\"v\":" + std::to_string(RECORD_VERSION) + ",\"seeders\":[";
    for (size_t i = 0; i < h->boot.size(); i++)
        rec += (i ? "," : "") + remote_json(h->boot[i]);
    rec += "],\"keys\":[";
    size_t n = 0;
    for (const auto &[kid, k] : h->keys)
        rec += (n++ ? "," : "") + key_json(k);
    rec += "],\"give\":[";
    n = 0;
    for (const std::string &b : h->give)
        rec += (n++ ? ",\"" : "\"") + b + "\"";
    rec += "],\"keep\":" + std::to_string(h->keep) + "}";
    if (puddle_record_put(storage_, COLLECTION, pool.c_str(), rec.data(), rec.size()) != 0)
        puddle_log(PUDDLE_LOG_WARN, "pool %.12s: cannot keep its record", pool.c_str());
}

Peer::Held *Peer::held(const std::string &pool)
{
    auto it = pools_.find(pool);
    return it == pools_.end() ? nullptr : &it->second;
}

int64_t Peer::now()
{
    return opt_.now_ms ? opt_.now_ms() : puddle_wall_ms();
}

int64_t Peer::stamp(int64_t after)
{
    int64_t t = std::max(now(), after + 1);
    if (t <= last_ts_)
        t = last_ts_ + 1;
    return last_ts_ = t;
}

bool Peer::seeding(Held &h)
{
    if (opt_.always_seeds)
        return true;
    const State &s = h.replica->state();
    auto m = s.members.find(me_.id);
    return m != s.members.end() && !m->second.address.empty();
}

/* the seeders to talk to: the Pool's, or the ones we were told of while we know none */
std::vector<Remote> Peer::peers_of(Held &h)
{
    std::vector<Remote> out = h.replica->seeders(me_.id);
    for (const Remote &b : h.boot)
        if (b.id != me_.id && std::none_of(out.begin(), out.end(), [&](const Remote &r) { return r.id == b.id; }))
            out.push_back(b);
    return out;
}

/* Who to pass a new event to. Nodes first for a member who doesn't seed, so friends' Puddles are spared. */
void Peer::spread(Held &h, const std::string &event_id, const std::string &from)
{
    std::vector<Remote> to = peers_of(h);
    to.erase(std::remove_if(to.begin(), to.end(), [&](const Remote &r) { return r.id == from; }), to.end());
    std::shuffle(to.begin(), to.end(), rng_);
    int n = opt_.fanout;
    if (!seeding(h)) {
        n = opt_.member_fanout;
        std::stable_partition(to.begin(), to.end(), [](const Remote &r) { return r.node; });
    }
    for (size_t i = 0; i < to.size() && i < (size_t)n; i++)
        h.queue[to[i].id].insert(event_id);
}

Took Peer::take(Held &h, const std::string &text, const std::string &sig, std::vector<std::string> *added)
{
    Event e;
    if (!parse_event(text, sig, &e) || e.ts > now() + AHEAD_MS)
        return Took::Refused;
    Took t = h.replica->add(text, sig);
    if (t == Took::New && added)
        added->push_back(e.id);
    return t;
}

/* A seeder passes on what is new to it. Done once for a batch: who is who is worked out again after every admin event. */
void Peer::gossip(Held &h, const std::vector<std::string> &added, const std::string &from)
{
    if (added.empty() || !seeding(h))
        return;
    for (const std::string &id : added)
        spread(h, id, from);
}

/* A batch, in whatever order: what has to wait for another in it is tried again. How many were new. */
size_t Peer::take_all(Held &h, const std::vector<std::string> &items, const std::string &from, bool pass_on,
                      std::vector<std::string> *damaged)
{
    std::vector<std::pair<std::string, std::string>> wait;
    for (const std::string &it : items) {
        std::string text, sig;
        if (json_get_raw(it, "event", &text) && json_get(it, "sig", &sig))
            wait.emplace_back(text, sig);
    }
    size_t taken = 0;
    std::vector<std::string> added;
    for (bool more = true; more;) {
        more = false;
        for (auto it = wait.begin(); it != wait.end();) {
            Took t = take(h, it->first, it->second, &added);
            if (t == Took::Later) {
                ++it;
                continue;
            }
            Event e; /* one ahead of our clock is early, not wrong */
            if (t == Took::Refused && damaged && damaged->size() < 8 && !(parse_event(it->first, it->second, &e) && e.ts > now() + AHEAD_MS))
                damaged->push_back(sha256_hex(it->first));
            taken += t == Took::New;
            more = more || t == Took::New;
            it = wait.erase(it);
        }
    }
    if (pass_on)
        gossip(h, added, from);
    return taken;
}

bool Peer::publish(Held &h, const std::string &log, const std::string &type, const std::string &fields, int64_t ts,
                   std::string *id)
{
    std::string seen;
    if (log == h.replica->id() && type != "pool.create")
        seen = ",\"seen\":" + heads_json(*h.replica);
    std::string text = build_event(type, h.replica->id(), log, me_.id, ts, seen + fields);
    std::string sig = sign_text(me_, EVENT_DOMAIN, text);
    if (sig.empty() || h.replica->add(text, sig) != Took::New)
        return false;
    std::string eid = sha256_hex(text);
    if (id)
        *id = eid;
    spread(h, eid, me_.id);
    return true;
}

std::string Peer::create(const std::string &name, const std::vector<std::string> &founders, const std::string &first_channel)
{
    Lock hold(mu_);
    if (name.empty() || name.size() > NAME_MAX_BYTES || !me_.chain)
        return "";
    std::set<std::string> others(founders.begin(), founders.end());
    others.erase(me_.id);
    for (const std::string &f : others)
        if (!pp_id_valid(f.c_str()))
            return "";
    int64_t ts = stamp();
    std::string nonce = random_hex(16), pool = pool_id(me_.id, ts, nonce);
    Key key;
    if (!new_key(&key))
        return "";
    std::string sealed = sealed_fields(key, content_context(pool, pool, me_.id, ts), name);
    Held h;
    h.replica = std::make_unique<Replica>(pool, store_);
    h.keys[key_id(key)] = key;
    if (sealed.empty() || !publish(h, pool, "pool.create",
                                   sealed + ",\"nonce\":\"" + nonce + "\",\"chain\":" + json_str(me_.chain()), ts, nullptr))
        return "";
    pools_.emplace(pool, std::move(h));
    save(pool);
    add_channel(pool, first_channel);
    for (const std::string &f : others)
        add_founder(pool, f);
    return pool;
}

bool Peer::auth(Held &h)
{
    const State &s = h.replica->state();
    auto m = s.members.find(me_.id);
    return m != s.members.end() && m->second.in && m->second.auth;
}

void Peer::learn_keys(const std::string &pool, Held &h)
{
    const State &s = h.replica->state();
    bool learnt = false;
    for (bool more = true; more;) {
        more = false;
        if (me_.unseal)
            for (const Grant &g : s.grants) {
                unsigned char enc[32], ct[48];
                Key k;
                if (g.member == me_.id && !h.keys.count(g.kid) && box_parts(g.box, enc, ct) &&
                    me_.unseal(box_info(pool, g.kid), enc, ct, &k) && key_id(k) == g.kid) {
                    h.keys[g.kid] = k;
                    more = learnt = true;
                }
            }
        for (const Epoch &e : s.keys) {
            auto have = h.keys.find(e.kid);
            if (have == h.keys.end())
                continue;
            Key newer = have->second;
            for (const auto &[kid, sealed] : e.prev) {
                std::string plain;
                if (h.keys.count(kid) || !open_text(newer, pool + "\nprev\n" + e.kid, sealed, &plain) || plain.size() != 32)
                    continue;
                Key old;
                std::copy(plain.begin(), plain.end(), old.begin());
                if (key_id(old) == kid) {
                    h.keys[kid] = old;
                    more = learnt = true;
                }
            }
        }
    }
    if (learnt)
        save(pool);
}

const Key *Peer::writing_key(Held &h, std::string *kid)
{
    const State &s = h.replica->state();
    if (s.keys.empty())
        return nullptr;
    *kid = s.keys.back().kid;
    if (!h.keys.count(*kid))
        learn_keys(h.replica->id(), h);
    auto k = h.keys.find(*kid);
    return k == h.keys.end() ? nullptr : &k->second;
}

void Peer::maintain(const std::string &pool)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return;
    learn_keys(pool, *h);
    if (!auth(*h))
        return;
    /* the keys no later one carries: together they open everything */
    auto tips = [&] {
        const State &s = h->replica->state();
        std::set<std::string> carried, out;
        for (const Epoch &e : s.keys)
            for (const auto &[kid, sealed] : e.prev)
                carried.insert(kid);
        for (const Epoch &e : s.keys)
            if (!carried.count(e.kid))
                out.insert(e.kid);
        return out;
    };
    if (h->replica->state().stale_key) {
        Key key;
        if (!new_key(&key))
            return;
        std::string kid = key_id(key), prev;
        size_t n = 0;
        for (const std::string &old : tips()) {
            auto k = h->keys.find(old);
            if (k == h->keys.end() || n == PREV_MAX)
                continue;
            std::string sealed = seal_text(key, pool + "\nprev\n" + kid, std::string(k->second.begin(), k->second.end()));
            prev += (n++ ? "," : "") + ("{\"k\":\"" + old + "\",\"enc\":\"" + sealed + "\"}");
        }
        h->keys[kid] = key;
        save(pool);
        if (!publish(*h, pool, "key.new", ",\"k\":\"" + kid + "\",\"prev\":[" + prev + "]",
                     stamp(h->replica->latest_admin()), nullptr))
            return;
    }
    for (const std::string &kid : tips()) {
        auto k = h->keys.find(kid);
        if (k == h->keys.end())
            continue;
        const State &s = h->replica->state();
        std::set<std::pair<std::string, int64_t>> granted;
        for (const Grant &g : s.grants)
            if (g.kid == kid)
                granted.emplace(g.member, g.seq);
        std::vector<std::string> to;
        for (const auto &[id, m] : s.members) {
            Key enc;
            int64_t seq = 0;
            if (!m.in || m.holds == kid || !h->replica->encryption_key(id, &enc, &seq) || granted.count({ id, seq }))
                continue;
            std::string box = box_key(enc, pool, k->second);
            if (!box.empty())
                to.push_back("{\"id\":\"" + id + "\",\"seq\":" + std::to_string(seq) + ",\"box\":\"" + box + "\"}");
        }
        for (size_t at = 0; at < to.size(); at += GRANT_MAX) {
            std::string list;
            for (size_t i = at; i < to.size() && i < at + GRANT_MAX; i++)
                list += (i > at ? "," : "") + to[i];
            publish(*h, pool, "key.grant", ",\"k\":\"" + kid + "\",\"to\":[" + list + "]", stamp(h->replica->latest_admin()),
                    nullptr);
        }
    }
}

bool Peer::read(const std::string &pool, const Event &e, Content *out)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    std::string kid = e.get("k"), plain, files;
    if (!h->keys.count(kid))
        learn_keys(pool, *h);
    auto k = h->keys.find(kid);
    if (k == h->keys.end() || !open_text(k->second, content_context(pool, e.log, e.sender, e.ts), e.get("enc"), &plain))
        return false;
    Content c;
    json_get(plain, "body", &c.body);
    json_get(plain, "ref", &c.ref);
    if (json_get_raw(plain, "files", &files))
        for (const std::string &s : json_items(files)) {
            FileRef f;
            std::string key;
            json_get(s, "name", &f.name);
            json_get(s, "mime", &f.mime);
            if (c.files.size() < FILES_MAX && json_get(s, "blob", &f.blob) && f.blob.size() == 64 &&
                f.blob.find_first_not_of("0123456789abcdef") == std::string::npos && json_get(s, "key", &key) &&
                unb64_key(key, &f.key) && json_get_int(s, "size", &f.size)) {
                auto ref = h->replica->blobs().find(f.blob);
                f.sealed = ref == h->replica->blobs().end() ? 0 : ref->second.size;
                c.files.push_back(std::move(f));
            }
        }
    *out = std::move(c);
    return true;
}

std::string Peer::name(const std::string &pool, const Sealed &sealed)
{
    Lock hold(mu_);
    Held *h = held(pool);
    std::string plain;
    if (!h)
        return "";
    if (!h->keys.count(sealed.kid))
        learn_keys(pool, *h);
    auto k = h->keys.find(sealed.kid);
    if (k == h->keys.end() ||
        !open_text(k->second, content_context(pool, sealed.log, sealed.sender, sealed.ts), sealed.enc, &plain))
        return "";
    return plain;
}

bool Peer::rename(const std::string &pool, const std::string &channel, const std::string &name)
{
    Lock hold(mu_);
    Held *h = held(pool);
    std::string kid;
    if (!h || name.empty() || name.size() > NAME_MAX_BYTES || !auth(*h) ||
        (!channel.empty() && !h->replica->state().channels.count(channel)))
        return false;
    const Key *key = writing_key(*h, &kid);
    if (!key)
        return false;
    int64_t ts = stamp(h->replica->latest_admin());
    std::string sealed = sealed_fields(*key, content_context(pool, pool, me_.id, ts), name);
    return !sealed.empty() &&
           publish(*h, pool, channel.empty() ? "pool.rename" : "channel.rename",
                   (channel.empty() ? "" : ",\"channel\":" + json_str(channel)) + sealed, ts, nullptr);
}

bool Peer::act(const std::string &pool, const std::string &type, const std::string &fields)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    if (m == s.members.end() || !m->second.in)
        return false;
    static const char *const anyones[] = { "member.leave", "member.keys",   "seeder.on",    "seeder.off",
                                           "lagoon.add",   "lagoon.remove", "lagoons.allow", "voice.add", "voice.remove" }; /* some checked by the caller */
    if (!m->second.auth && std::none_of(std::begin(anyones), std::end(anyones), [&](const char *k) { return type == k; }))
        return false;
    return publish(*h, pool, type, fields, stamp(h->replica->latest_admin()), nullptr);
}

bool Peer::add_channel(const std::string &pool, const std::string &name)
{
    return new_channel(pool, name, "");
}

bool Peer::add_voice_channel(const std::string &pool, const std::string &name, const std::string &choice)
{
    return voice_choice_ok(choice) && new_channel(pool, name, ",\"kind\":\"voice\",\"voice\":" + json_str(choice));
}

bool Peer::set_channel_voice(const std::string &pool, const std::string &channel, const std::string &choice)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !voice_choice_ok(choice) || !h->replica->state().voice_channels.count(channel))
        return false;
    return act(pool, "channel.voice", ",\"channel\":" + json_str(channel) + ",\"voice\":" + json_str(choice));
}

bool Peer::add_voice_server(const std::string &pool, const Key &sign, const Key &seal, const std::string &address,
                            const std::string &location)
{
    Lock hold(mu_);
    if (!may_add_node(pool) || (!location.empty() && !location_ok(location)))
        return false;
    return act(pool, "voice.add",
               ",\"node\":\"" + node_id(sign) + "\",\"key\":" + key_json(sign) + ",\"seal\":" + key_json(seal) +
                   ",\"address\":" + json_str(address) + ",\"location\":" + json_str(location));
}

bool Peer::remove_voice_server(const std::string &pool, const std::string &server)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    auto by = s.voice_by.find(server);
    if (m == s.members.end() || !m->second.in || by == s.voice_by.end() || (!m->second.auth && by->second != me_.id))
        return false;
    return act(pool, "voice.remove", ",\"node\":" + json_str(server));
}

std::vector<VoiceServer> Peer::voice_servers(const std::string &pool, const std::string &channel)
{
    Lock hold(mu_);
    std::vector<std::pair<std::string, VoiceServer>> found;
    if (Held *h = held(pool)) {
        const State &s = h->replica->state();
        auto c = s.voice_channels.find(channel);
        if (c != s.voice_channels.end())
            for (const auto &[id, v] : s.voice)
                if (voice_matches(c->second, id, v.location))
                    found.emplace_back(sha256_hex(channel + "\n" + id), v);
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    std::vector<VoiceServer> out;
    for (auto &[order, v] : found)
        out.push_back(std::move(v));
    return out;
}

int Peer::voice_call(const std::string &pool, const std::string &server, const std::string &what, const std::string &body,
                     std::string *reply)
{
    VoiceServer to;
    {
        Lock hold(mu_);
        Held *h = held(pool);
        if (!h)
            return 0;
        const State &s = h->replica->state();
        auto v = s.voice.find(server);
        if (v == s.voice.end())
            return 0;
        to = v->second;
    }
    return net_.call(to, "POST", "/pool/v1/" + pool + "/voice/" + what, body, reply);
}

bool Peer::voice_admits(const std::string &pool, const std::string &channel, const std::string &member)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(member);
    auto c = s.voice_channels.find(channel);
    auto v = s.voice.find(me_.id);
    return m != s.members.end() && m->second.in && c != s.voice_channels.end() && v != s.voice.end() &&
           voice_matches(c->second, me_.id, v->second.location);
}

bool Peer::voice_key(const std::string &pool, Key *out)
{
    Lock hold(mu_);
    Held *h = held(pool);
    std::string kid;
    const Key *k = h ? writing_key(*h, &kid) : nullptr;
    if (k)
        *out = *k;
    return k != nullptr;
}

bool Peer::voice_key_named(const std::string &pool, const std::string &kid_start, Key *out)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || kid_start.size() < 2 * VOICE_KID_LEN)
        return false;
    learn_keys(pool, *h);
    for (const auto &[kid, k] : h->keys)
        if (kid.compare(0, kid_start.size(), kid_start) == 0) {
            *out = k;
            return true;
        }
    return false;
}

bool Peer::new_channel(const std::string &pool, const std::string &name, const std::string &more)
{
    Lock hold(mu_);
    Held *h = held(pool);
    std::string kid;
    if (!h || name.empty() || name.size() > NAME_MAX_BYTES || !auth(*h))
        return false;
    const Key *key = writing_key(*h, &kid);
    if (!key)
        return false;
    int64_t ts = stamp(h->replica->latest_admin());
    std::string nonce = random_hex(16), sealed = sealed_fields(*key, content_context(pool, pool, me_.id, ts), name);
    return !sealed.empty() &&
           publish(*h, pool, "channel.create",
                   ",\"channel\":\"" + channel_id(pool, ts, nonce) + "\",\"nonce\":\"" + nonce + "\"" + more + sealed, ts, nullptr);
}

bool Peer::add_founder(const std::string &pool, const std::string &who)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !pp_id_valid(who.c_str()))
        return false;
    const State &s = h->replica->state();
    auto me = s.members.find(me_.id), them = s.members.find(who);
    if (me == s.members.end() || !me->second.founder || (them != s.members.end() && them->second.founder))
        return false;
    return publish(*h, pool, "founder.add", ",\"member\":" + json_str(who), stamp(h->replica->latest_admin()), nullptr);
}

bool Peer::add_node(const std::string &pool, const Key &sign, const Key &seal, const std::string &address)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !may_add_node(pool))
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    /* an Auth Puddle's is a "node.add", which builds from before "lagoon.add" know too */
    return act(pool, m->second.auth ? "node.add" : "lagoon.add",
               ",\"node\":\"" + node_id(sign) + "\",\"key\":" + key_json(sign) + ",\"seal\":" + key_json(seal) +
                   ",\"address\":" + json_str(address));
}

bool Peer::may_add_node(const std::string &pool)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    return m != s.members.end() && m->second.in && (m->second.founder || s.members_lagoons);
}

bool Peer::remove_node(const std::string &pool, const std::string &node)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    auto by = s.node_by.find(node);
    if (m == s.members.end() || !m->second.in || by == s.node_by.end() || (!m->second.auth && by->second != me_.id))
        return false;
    return act(pool, m->second.auth ? "node.remove" : "lagoon.remove", ",\"node\":" + json_str(node));
}

bool Peer::allow_lagoons(const std::string &pool, bool on)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    if (m == s.members.end() || !m->second.founder)
        return false;
    return act(pool, "lagoons.allow", on ? ",\"on\":1" : ",\"on\":0");
}

bool Peer::seed(const std::string &pool, const std::string &address)
{
    if (address.size() > 200)
        return false;
    return address.empty() ? act(pool, "seeder.off", "") : act(pool, "seeder.on", ",\"address\":" + json_str(address));
}

/* Publish a new seeder.on only where we already seed. Earlier addresses remain in the signed log. */
void Peer::refresh_seeding_address(const std::string &address)
{
    if (address.empty())
        return; /* no public address available; an empty seed() would turn seeding off */
    Lock hold(mu_);
    for (auto &[pool, h] : pools_) {
        const auto &members = h.replica->state().members;
        auto me = members.find(me_.id);
        if (me != members.end() && me->second.in && !me->second.address.empty() && me->second.address != address)
            seed(pool, address);
    }
}

bool Peer::message(const std::string &pool, const std::string &channel, const std::string &body, const std::string &ref,
                   std::string *id, const std::vector<FileRef> &files)
{
    Lock hold(mu_);
    Held *h = held(pool);
    std::string kid;
    bool sent = false;
    if (h && (!body.empty() || !files.empty()) && body.size() <= BODY_MAX_BYTES && files.size() <= FILES_MAX &&
        h->replica->welcome(me_.id) && h->replica->state().channels.count(channel)) {
        const Key *key = writing_key(*h, &kid);
        std::string plain = "{\"body\":" + json_str(body), list, blobs;
        if (!ref.empty())
            plain += ",\"ref\":" + json_str(ref);
        for (const FileRef &f : files) {
            list += (list.empty() ? "" : ",") + ("{\"blob\":\"" + f.blob + "\",\"key\":" + key_json(f.key) + ",\"name\":" +
                                                  json_str(f.name) + ",\"mime\":" + json_str(f.mime) + ",\"size\":" +
                                                  std::to_string(f.size) + "}");
            blobs += (blobs.empty() ? "" : ",") + ("{\"id\":\"" + f.blob + "\",\"size\":" + std::to_string(f.sealed) + "}");
        }
        plain += (files.empty() ? "" : ",\"files\":[" + list + "]") + "}";
        if (key) {
            int64_t ts = stamp(h->replica->latest_admin());
            std::string fields = sealed_fields(*key, content_context(pool, channel, me_.id, ts), plain);
            if (!files.empty())
                fields += ",\"blobs\":[" + blobs + "]";
            sent = !fields.empty() && fields.size() < EVENT_MAX - 1024 && publish(*h, channel, "message", fields, ts, id);
        }
    }
    for (const FileRef &f : files) {
        sealing_[pool].erase(f.blob);
        if (!sent)
            remove_file(storage_, pool, f.blob);
        else if (!seeding(*h))
            h->give.insert(f.blob);
    }
    if (sent && !files.empty()) {
        h->next_files = 0;
        save(pool);
    }
    return sent;
}

bool Peer::redact(const std::string &pool, const std::string &channel, const std::string &message_id)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !h->replica->welcome(me_.id))
        return false;
    const Event *e = h->replica->event(message_id);
    const State &s = h->replica->state();
    auto m = s.members.find(me_.id);
    if (!e || e->log != channel || e->type != "message" || m == s.members.end() || (e->sender != me_.id && !m->second.auth))
        return false;
    return publish(*h, channel, "redact", ",\"ref\":" + json_str(message_id), stamp(std::max(e->ts, h->replica->latest_admin())),
                   nullptr);
}

std::string Peer::invite(const std::string &pool, int64_t lifetime_ms, int uses)
{
    Lock hold(mu_);
    Held *h = held(pool);
    Link l;
    if (!h || !h->replica->seeder(me_.id, &l.seeder))
        return "";
    auto m = h->replica->state().members.find(me_.id);
    if (!m->second.auth)
        return "";
    int64_t t = stamp(h->replica->latest_admin()); /* a join sorts after this, so after all we have done */
    l.pool = pool;
    l.invite = "{\"pool\":\"" + pool + "\",\"by\":\"" + me_.id + "\",\"ts\":" + std::to_string(t) +
               ",\"expires\":" + std::to_string(lifetime_ms > 0 ? t + lifetime_ms : 0) + ",\"uses\":" + std::to_string(uses) +
               ",\"nonce\":\"" + random_hex(16) + "\",\"seen\":" + heads_json(*h->replica) + "}";
    std::string kid;
    if (const Key *key = writing_key(*h, &kid)) {
        l.has_key = true;
        l.content = *key;
        l.invite.insert(l.invite.size() - 1, ",\"k\":\"" + kid + "\""); /* so nobody need be granted what the link gave */
    }
    l.invite_sig = sign_text(me_, INVITE_DOMAIN, l.invite);
    return l.invite_sig.empty() ? "" : format_link(l);
}

bool Peer::may_invite(const std::string &pool)
{
    Lock hold(mu_);
    Held *h = held(pool);
    Remote self;
    if (!h || !h->replica->seeder(me_.id, &self))
        return false;
    return h->replica->state().members.find(me_.id)->second.auth;
}

int Peer::join(const std::string &link, std::string *pool, std::string *why)
{
    Link l;
    if (!parse_link(link, &l) || l.invite.empty() || !me_.chain) {
        *why = "bad_link";
        return -1;
    }
    {
        Lock hold(mu_);
        Held *h = held(l.pool);
        if (h && h->replica->welcome(me_.id)) {
            *why = "already_joined";
            return -1;
        }
    }
    std::string text, sig;
    {
        Lock hold(mu_);
        int64_t invited = 0;
        json_get_int(l.invite, "ts", &invited);
        std::string seen;
        if (!json_get_raw(l.invite, "seen", &seen)) {
            *why = "bad_link";
            return -1;
        }
        text = build_event("member.join", l.pool, l.pool, me_.id, stamp(invited),
                           ",\"seen\":" + seen + ",\"chain\":" + json_str(me_.chain()) + ",\"invite\":" + l.invite +
                               ",\"invite_sig\":" + json_str(l.invite_sig));
        sig = sign_text(me_, EVENT_DOMAIN, text);
    }
    std::string reply;
    int st = net_.call(l.seeder, "POST", "/pool/v1/" + l.pool + "/join",
                       "{\"chain\":" + json_str(me_.chain()) + ",\"event\":" + text + ",\"sig\":" + json_str(sig) + "}", &reply);
    if (st != 200) {
        *why = st == 0 ? "offline" : "refused";
        return -1;
    }
    {
        Lock hold(mu_);
        Held &h = pools_[l.pool];
        if (!h.replica)
            h.replica = std::make_unique<Replica>(l.pool, store_);
        h.boot = { l.seeder };
        h.attached = l.seeder.id;
        if (l.has_key)
            h.keys[key_id(l.content)] = l.content;
        save(l.pool);
    }
    sync(l.pool);
    {
        Lock hold(mu_);
        Held *h = held(l.pool);
        Took t = h->replica->add(text, sig); /* usually came with the sync already */
        if ((t != Took::New && t != Took::Had) || !h->replica->welcome(me_.id)) {
            *why = "not_admitted";
            return -1;
        }
    }
    *pool = l.pool;
    return 0;
}

void Peer::follow(const std::string &pool, const Remote &seeder)
{
    Lock hold(mu_);
    Held &h = pools_[pool];
    if (!h.replica)
        h.replica = std::make_unique<Replica>(pool, store_);
    h.boot = { seeder };
    h.next_sync = 0;
    save(pool);
}

void Peer::forget(const std::string &pool)
{
    Lock hold(mu_);
    pools_.erase(pool);
    sealing_.erase(pool);
    remove_pool_files(storage_, pool);
    if (storage_)
        puddle_record_remove(storage_, COLLECTION, pool.c_str());
}

std::string Peer::export_record(const std::string &pool)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return "";
    std::map<std::string, Remote> boot;
    for (const Remote &r : h->boot)
        boot[r.id] = r;
    std::string rec = "{\"seeders\":[";
    size_t n = 0;
    for (const auto &[id, r] : boot)
        rec += (n++ ? "," : "") + remote_json(r);
    rec += "],\"keys\":[";
    n = 0;
    for (const auto &[kid, k] : h->keys)
        rec += (n++ ? "," : "") + key_json(k);
    return rec + "],\"keep\":" + std::to_string(h->keep) + "}";
}

bool Peer::adopt(const std::string &pool, const std::string &record)
{
    Lock hold(mu_);
    if (!pp_id_valid(pool.c_str()))
        return false;
    Held &h = pools_[pool];
    if (!h.replica)
        h.replica = std::make_unique<Replica>(pool, store_);
    std::string list;
    if (json_get_raw(record, "seeders", &list))
        for (const std::string &s : json_items(list)) {
            Remote r;
            if (remote_parse(s, &r) &&
                std::none_of(h.boot.begin(), h.boot.end(), [&](const Remote &b) { return b.id == r.id; }))
                h.boot.push_back(r);
        }
    if (json_get_raw(record, "keys", &list))
        for (const std::string &s : json_items(list)) {
            Key k;
            if (s.size() > 2 && unb64_key(s.substr(1, s.size() - 2), &k))
                h.keys[key_id(k)] = k;
        }
    int64_t keep = -1;
    if (json_get_int(record, "keep", &keep) && keep >= 0)
        h.keep = (int)keep;
    h.next_sync = 0;
    save(pool);
    return true;
}

size_t Peer::copied(const std::string &pool, const std::vector<std::string> &items)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return 0;
    size_t n = take_all(*h, items, me_.id, false);
    if (n)
        learn_keys(pool, *h);
    return n;
}

void Peer::rolled(const Key &pub)
{
    struct Out {
        std::string pool, body;
        std::vector<Remote> to;
    };
    std::vector<Out> out;
    {
        Lock hold(mu_);
        me_.pub = pub;
        std::string chain = me_.chain ? me_.chain() : "";
        for (auto &[pool, h] : pools_) {
            std::vector<Key> keys;
            Key enc;
            uint64_t seq = 0, had = 0;
            std::string old = h.replica->current_chain(me_.id);
            if (old.empty() || !h.replica->welcome(me_.id) || !chain_keys(chain, me_.id, &keys, &enc, &seq) ||
                !chain_keys(old, me_.id, &keys, &enc, &had) || seq <= had)
                continue;
            std::vector<Remote> to = peers_of(h);
            /* First the list of what we signed with the keys before, then the change that ends them: it follows the list, so
             * nobody has the one without the other (wiki protocol/pools, "Changing keys"). */
            std::vector<std::string> mine;
            for (const std::string &log : h.replica->logs())
                if (log != pool)
                    for (const Event *e : h.replica->log(log))
                        if (e->sender == me_.id && e->key < (int)seq)
                            mine.push_back(e->id);
            auto say = [&](const std::string &type, const std::string &fields) {
                std::string text = build_event(type, pool, pool, me_.id, stamp(h.replica->latest_admin()),
                                               ",\"seen\":" + heads_json(*h.replica) + ",\"chain\":" + json_str(chain) + fields);
                std::string sig = sign_text(me_, EVENT_DOMAIN, text);
                if (h.replica->add(text, sig) == Took::New)
                    out.push_back({ pool, "{\"chain\":" + json_str(chain) + ",\"event\":" + text + ",\"sig\":" + json_str(sig) + "}", to });
            };
            for (size_t at = 0; at < mine.size(); at += SEALED_MAX) {
                std::string ids;
                for (size_t i = at; i < mine.size() && i < at + SEALED_MAX; i++)
                    ids += (ids.empty() ? "\"" : ",\"") + mine[i] + "\"";
                say("member.sealed", ",\"ids\":[" + ids + "]");
            }
            say("member.keys", ",\"strict\":1");
        }
    }
    for (const Out &o : out) /* the seeders know only the old key: this route takes the chain as proof */
        for (const Remote &r : o.to) {
            std::string reply;
            net_.call(r, "POST", "/pool/v1/" + o.pool + "/join", o.body, &reply);
        }
}

std::vector<std::string> Peer::pools()
{
    Lock hold(mu_);
    std::vector<std::string> out;
    for (const auto &[id, h] : pools_)
        out.push_back(id);
    return out;
}

bool Peer::with(const std::string &pool, const std::function<void(Replica &)> &fn)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return false;
    fn(*h->replica);
    return true;
}

bool Peer::knows(const std::string &sender, const std::string &kid, Key *key)
{
    Lock hold(mu_);
    for (auto &[id, h] : pools_) {
        char k[65];
        if (!h.replica->current_key(sender, key))
            continue;
        pp_key_id(key->data(), k);
        if (kid == k)
            return true;
    }
    return false;
}

std::map<std::string, std::string> Peer::callers()
{
    Lock hold(mu_);
    std::map<std::string, std::string> out;
    for (auto &[id, h] : pools_) {
        if (!seeding(h))
            continue;
        for (const auto &[who, m] : h.replica->state().members) {
            std::string chain = m.in && !m.banned && who != me_.id ? h.replica->current_chain(who) : "";
            if (!chain.empty())
                out[who] = chain;
        }
    }
    return out;
}

std::map<std::string, Key> Peer::node_callers()
{
    Lock hold(mu_);
    std::map<std::string, Key> out;
    for (auto &[id, h] : pools_) {
        if (!seeding(h))
            continue;
        for (const auto &[who, n] : h.replica->state().nodes)
            out[who] = n.sign;
        for (const auto &[who, n] : h.replica->state().voice)
            out[who] = n.sign;
    }
    return out;
}

Answer Peer::handle(const std::string &sender, const std::string &method, const std::string &path, const std::string &body)
{
    Answer a;
    size_t slash = path.find('/');
    if (slash == std::string::npos)
        return a;
    std::string pool = path.substr(0, slash), rest = path.substr(slash + 1);

    if (rest.compare(0, 6, "voice/") == 0) { /* only members, only where voice is carried; joining takes a while: no lock */
        {
            Lock hold(mu_);
            Held *h = held(pool);
            if (!voice_ || method != "POST" || !h)
                return a;
            const State &s = h->replica->state();
            auto m = s.members.find(sender);
            if (m == s.members.end() || !m->second.in)
                return a;
        }
        return voice_(pool, sender, rest.substr(6), body);
    }

    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !seeding(*h))
        return a;
    Replica &r = *h->replica;

    if (method == "POST" && rest == "join") {
        std::string text, sig;
        Event e;
        if (!json_get_raw(body, "event", &text) || !json_get(body, "sig", &sig) || !parse_event(text, sig, &e) ||
            (e.type != "member.join" && e.type != "member.keys" && e.type != "member.sealed") || e.sender != sender || e.log != pool)
            return a;
        /* only what would count is kept: an invite used up or run out leaves nothing behind */
        if (e.type != "member.join" && !r.state().members.count(sender))
            return a;
        if (e.type == "member.join" && !r.has(e.id)) {
            std::string invite, by, nonce;
            int64_t expires = 0, uses = 0;
            if (!json_get_raw(text, "invite", &invite) || !json_get(invite, "by", &by) || !json_get(invite, "nonce", &nonce))
                return a;
            json_get_int(invite, "expires", &expires);
            json_get_int(invite, "uses", &uses);
            const State &s = r.state();
            auto inviter = s.members.find(by);
            auto already = s.members.find(sender);
            if (inviter == s.members.end() || !inviter->second.auth || (expires && now() > expires) ||
                (already != s.members.end() && already->second.banned))
                return a;
            if (uses) {
                int64_t used = 0;
                for (const Event *old : r.log(pool)) {
                    std::string inv, n;
                    used += old->type == "member.join" && json_get_raw(old->text, "invite", &inv) && json_get(inv, "nonce", &n) &&
                            n == nonce;
                }
                if (used >= uses)
                    return a;
            }
        }
        std::vector<std::string> added;
        Took t = take(*h, text, sig, &added);
        gossip(*h, added, sender);
        if ((t != Took::New && t != Took::Had) || !r.welcome(sender))
            return a;
        a.status = 200;
        a.body = "{}";
        return a;
    }

    if (!r.welcome(sender))
        return a;

    if (rest.compare(0, 6, "files/") == 0) { /* only those of messages that are passed on */
        std::string blob = rest.substr(6), index;
        size_t cut = blob.find('/');
        if (cut != std::string::npos) {
            index = blob.substr(cut + 1);
            blob.resize(cut);
        }
        auto ref = r.blobs().find(blob);
        if (ref == r.blobs().end() || index.size() > 6 || index.find_first_not_of("0123456789") != std::string::npos)
            return a;
        size_t n = index.empty() ? 0 : std::stoul(index);
        if (method == "GET" && cut == std::string::npos) {
            if (!get_manifest(storage_, pool, blob, &a.body))
                return a;
        } else if (method == "GET") {
            if (!get_chunk(storage_, pool, blob, n, &a.body))
                return a;
            a.binary = true;
        } else if (method == "POST" && cut == std::string::npos) {
            std::vector<size_t> missing;
            if (!missing_chunks(storage_, pool, blob, &missing) &&
                (!put_manifest(storage_, pool, blob, ref->second.size, body) || !missing_chunks(storage_, pool, blob, &missing)))
                return a;
            std::string want;
            for (size_t i : missing)
                want += (want.empty() ? "" : ",") + std::to_string(i);
            a.body = "{\"want\":[" + want + "]}";
        } else if (method == "POST") {
            if (!put_chunk(storage_, pool, blob, n, body))
                return a;
            a.body = "{}";
        } else {
            return a;
        }
        a.status = 200;
        return a;
    }

    if (method == "POST" && rest == "bad") {
        /* someone says a chunk we served was wrong: nothing is taken on their word, we check our own (#199) */
        std::string blob, chunk, event;
        int64_t n = 0;
        if (json_get(body, "event", &event)) { /* what we hold was checked when it arrived: its owner should know */
            puddle_log(PUDDLE_LOG_WARN, "pool %.12s: %.12s says an event we sent didn't check out (%.12s)", pool.c_str(), sender.c_str(),
                       event.c_str());
            a.status = 200;
            a.body = "{}";
            return a;
        }
        if (!json_get(body, "blob", &blob) || !json_get_int(body, "n", &n) || n < 0 || !r.blobs().count(blob))
            return a;
        puddle_log(PUDDLE_LOG_WARN, "pool %.12s: %.12s says chunk %lld of file %.12s was bad; checking ours", pool.c_str(), sender.c_str(),
                   (long long)n, blob.c_str());
        get_chunk(storage_, pool, blob, (size_t)n, &chunk);
        a.status = 200;
        a.body = "{}";
        return a;
    }

    if (method == "GET" && rest == "summary") {
        a.body = "{\"logs\":[";
        bool first = true;
        for (const std::string &log : r.logs()) {
            a.body += std::string(first ? "" : ",") + "{\"log\":\"" + log + "\",\"hash\":\"" + r.log_hash(log) + "\"}";
            first = false;
        }
        a.body += "]}";
        a.status = 200;
    } else if (method == "GET" && rest.compare(0, 5, "logs/") == 0) {
        std::string log = rest.substr(5);
        if (!pp_id_valid(log.c_str()))
            return a;
        a.body = "{\"days\":[";
        bool first = true;
        for (const Day &d : r.days(log)) {
            a.body += std::string(first ? "" : ",") + "{\"day\":" + std::to_string(d.day) + ",\"hash\":\"" + d.hash + "\"}";
            first = false;
        }
        a.body += "]}";
        a.status = 200;
    } else if (method == "POST" && rest == "events/pull") {
        std::string log, have;
        int64_t day = 0;
        if (!json_get(body, "log", &log) || !json_get_int(body, "day", &day) || !json_get_raw(body, "have", &have) ||
            day < 0 || day > 4102444800000LL / DAY_MS)
            return a;
        std::set<std::string> theirs, ours;
        for (const std::string &s : json_items(have))
            if (s.size() == HAVE_PREFIX + 2)
                theirs.insert(s.substr(1, HAVE_PREFIX));
        std::string events, want;
        bool more = false;
        for (const Event *e : r.day(log, day)) {
            std::string p = e->id.substr(0, HAVE_PREFIX);
            ours.insert(p);
            if (theirs.count(p))
                continue;
            if (!events.empty() && events.size() + e->text.size() + e->sig.size() > opt_.page_bytes) {
                more = true;
                continue;
            }
            events += (events.empty() ? "" : ",") + item(*e);
        }
        for (const std::string &p : theirs)
            if (!ours.count(p) && p.find_first_not_of("0123456789abcdef") == std::string::npos)
                want += (want.empty() ? "\"" : ",\"") + p + "\"";
        a.body = "{\"events\":[" + events + "],\"more\":" + (more ? "true" : "false") + ",\"want\":[" + want + "]}";
        a.status = 200;
    } else if (method == "POST" && rest == "events/push") {
        std::string list;
        if (!json_get_raw(body, "events", &list))
            return a;
        std::vector<std::string> items = json_items(list);
        if (items.size() > PUSH_MAX)
            return a;
        a.body = "{\"taken\":" + std::to_string(take_all(*h, items, sender, true)) + "}";
        a.status = 200;
    }
    return a;
}

void Peer::flush(const std::string &pool)
{
    struct Out {
        Remote to;
        std::string body;
    };
    std::vector<Out> out;
    {
        Lock hold(mu_);
        Held *h = held(pool);
        if (!h)
            return;
        std::vector<Remote> peers = peers_of(*h);
        for (auto &[seeder, ids] : h->queue) {
            auto to = std::find_if(peers.begin(), peers.end(), [&](const Remote &r) { return r.id == seeder; });
            if (to == peers.end())
                continue;
            std::vector<const Event *> events;
            for (const std::string &id : ids)
                if (const Event *e = h->replica->event(id))
                    events.push_back(e);
            std::sort(events.begin(), events.end(), [](const Event *a, const Event *b) { return a->ts < b->ts; });
            std::string list;
            size_t n = 0;
            for (const Event *e : events) {
                if (n == PUSH_MAX || (n && list.size() + e->text.size() > opt_.page_bytes))
                    break; /* the rest is found by the next comparison */
                list += (n++ ? "," : "") + item(*e);
            }
            if (n)
                out.push_back({ *to, "{\"events\":[" + list + "]}" });
        }
        h->queue.clear();
    }
    /* lost pushes are not kept: comparing summaries finds what did not arrive */
    for (const Out &o : out) {
        std::string reply;
        net_.call(o.to, "POST", "/pool/v1/" + pool + "/events/push", o.body, &reply);
    }
}

/* One day of one log from one seeder: what they have that we don't, and what we have that they asked for. */
bool Peer::pull_day(const std::string &pool, const Remote &from, const std::string &log, int64_t day)
{
    for (int page = 0; page < 1000; page++) {
        std::string body;
        {
            Lock hold(mu_);
            Held *h = held(pool);
            if (!h)
                return false;
            std::string have;
            for (const Event *e : h->replica->day(log, day))
                have += (have.empty() ? "\"" : ",\"") + e->id.substr(0, HAVE_PREFIX) + "\"";
            body = "{\"log\":\"" + log + "\",\"day\":" + std::to_string(day) + ",\"have\":[" + have + "]}";
        }
        std::string reply, events, want, more;
        if (net_.call(from, "POST", "/pool/v1/" + pool + "/events/pull", body, &reply) != 200 ||
            !json_get_raw(reply, "events", &events))
            return false;
        json_get_raw(reply, "want", &want);
        json_get_raw(reply, "more", &more);
        std::string push;
        size_t taken;
        std::vector<std::string> damaged;
        {
            Lock hold(mu_);
            Held *h = held(pool);
            if (!h)
                return false;
            taken = take_all(*h, json_items(events), from.id, false, &damaged);
            std::set<std::string> wanted;
            for (const std::string &s : json_items(want))
                if (s.size() == HAVE_PREFIX + 2)
                    wanted.insert(s.substr(1, HAVE_PREFIX));
            size_t n = 0;
            for (const Event *e : h->replica->day(log, day))
                if (n < PUSH_MAX && push.size() < opt_.page_bytes && wanted.count(e->id.substr(0, HAVE_PREFIX)))
                    push += (n++ ? "," : "") + item(*e);
        }
        if (!push.empty()) {
            std::string ignored;
            net_.call(from, "POST", "/pool/v1/" + pool + "/events/push", "{\"events\":[" + push + "]}", &ignored);
        }
        for (const std::string &id : damaged) {
            std::string ignored;
            net_.call(from, "POST", "/pool/v1/" + pool + "/bad", "{\"event\":\"" + id + "\"}", &ignored);
        }
        if (more != "true" || !taken)
            return true;
    }
    return true;
}

void Peer::sync(const std::string &pool)
{
    /* who to compare with: a seeder a few at random; a member who doesn't seed stays with one, and moves when it goes */
    std::vector<Remote> peers;
    bool seeds;
    {
        Lock hold(mu_);
        Held *h = held(pool);
        if (!h)
            return;
        peers = peers_of(*h);
        seeds = seeding(*h);
        std::shuffle(peers.begin(), peers.end(), rng_);
        std::stable_partition(peers.begin(), peers.end(), [](const Remote &r) { return r.node; });
        if (!seeds)
            std::stable_partition(peers.begin(), peers.end(), [&](const Remote &r) { return r.id == h->attached; });
        else
            std::shuffle(peers.begin(), peers.end(), rng_);
        h->next_sync = now() + (seeds ? opt_.seeder_sync_ms : opt_.member_sync_ms);
    }

    struct Source {
        Remote remote;
        std::map<std::string, std::string> logs; /* log -> their hash */
    };
    auto summary = [&](const Remote &from, Source *s) {
        std::string reply, logs;
        if (net_.call(from, "GET", "/pool/v1/" + pool + "/summary", "", &reply) != 200 || !json_get_raw(reply, "logs", &logs))
            return false;
        s->remote = from;
        for (const std::string &l : json_items(logs)) {
            std::string id, hash;
            if (json_get(l, "log", &id) && json_get(l, "hash", &hash) && pp_id_valid(id.c_str()))
                s->logs[id] = hash;
        }
        return true;
    };
    /* the days of `log` where `from` differs from us */
    auto differing = [&](const Remote &from, const std::string &log) {
        std::vector<int64_t> out;
        std::string reply, days;
        if (net_.call(from, "GET", "/pool/v1/" + pool + "/logs/" + log, "", &reply) != 200 || !json_get_raw(reply, "days", &days))
            return out;
        Lock hold(mu_);
        Held *h = held(pool);
        if (!h)
            return out;
        std::map<int64_t, std::string> ours;
        for (const Day &d : h->replica->days(log))
            ours[d.day] = d.hash;
        for (const std::string &s : json_items(days)) {
            int64_t day = 0;
            std::string hash;
            if (json_get_int(s, "day", &day) && json_get(s, "hash", &hash) && ours[day] != hash)
                out.push_back(day);
        }
        return out;
    };

    std::vector<Source> sources;
    for (const Remote &p : peers) {
        Source s;
        if (summary(p, &s))
            sources.push_back(std::move(s));
        if (sources.size() >= (size_t)(seeds ? 1 : opt_.sources))
            break;
    }
    if (sources.empty())
        return;
    {
        Lock hold(mu_);
        Held *h = held(pool);
        if (!h)
            return;
        if (!seeds)
            h->attached = sources[0].remote.id;
    }

    /* the admin log first: it says who may sign, and what the channels are */
    for (const Source &s : sources) {
        std::string mine;
        with(pool, [&](Replica &r) { mine = r.log_hash(pool); });
        auto theirs = s.logs.find(pool);
        if (theirs != s.logs.end() && theirs->second != mine)
            for (int64_t day : differing(s.remote, pool))
                pull_day(pool, s.remote, pool, day);
    }

    /* a newcomer knows one seeder until the admin log names the others: ask more of them now. A seeder compares with one, and
     * asks more when it has a lot to fetch. */
    bool behind = false;
    if (seeds)
        with(pool, [&](Replica &r) {
            for (const std::string &log : r.logs())
                behind = behind || (log != pool && sources[0].logs.count(log) && r.days(log).empty());
        });
    std::mt19937 order;
    {
        Lock hold(mu_);
        order.seed(rng_());
    }
    if ((!seeds || behind) && sources.size() < (size_t)opt_.sources) {
        std::vector<Remote> more;
        {
            Lock hold(mu_);
            Held *h = held(pool);
            if (!h)
                return;
            more = peers_of(*h);
            std::shuffle(more.begin(), more.end(), rng_);
        }
        for (const Remote &p : more) {
            if (sources.size() >= (size_t)opt_.sources)
                break;
            Source s;
            if (std::none_of(sources.begin(), sources.end(), [&](const Source &have) { return have.remote.id == p.id; }) &&
                summary(p, &s))
                sources.push_back(std::move(s));
        }
    }

    /* then the channels, the days shared out among the sources that have them */
    struct Task {
        std::string log;
        int64_t day;
    };
    std::vector<std::vector<Task>> tasks(sources.size());
    std::set<std::pair<std::string, int64_t>> planned;
    size_t turn = 0;
    for (const std::string &log : [&] {
             std::vector<std::string> logs;
             with(pool, [&](Replica &r) { logs = r.logs(); });
             return logs;
         }()) {
        if (log == pool || opt_.admin_only)
            continue;
        std::string mine;
        with(pool, [&](Replica &r) { mine = r.log_hash(log); });
        std::map<int64_t, std::vector<size_t>> who;
        for (size_t i = 0; i < sources.size(); i++) {
            auto theirs = sources[i].logs.find(log);
            if (theirs != sources[i].logs.end() && theirs->second != mine)
                for (int64_t day : differing(sources[i].remote, log))
                    who[day].push_back(i);
        }
        for (const auto &[day, have] : who)
            tasks[have[turn++ % have.size()]].push_back({ log, day });
    }
    /* each peer takes the days in its own order, so those catching up at once hold different ones and can get the rest from
     * each other (#200) */
    for (std::vector<Task> &list : tasks)
        std::shuffle(list.begin(), list.end(), order);
    auto work = [&](size_t i) {
        for (const Task &t : tasks[i])
            if (!pull_day(pool, sources[i].remote, t.log, t.day))
                break;
    };
    std::vector<std::thread> threads;
    for (size_t i = 1; i < sources.size(); i++)
        if (!tasks[i].empty())
            threads.emplace_back(work, i);
    work(0);
    for (std::thread &t : threads)
        t.join();
}

bool Peer::add_file(const std::string &pool, const std::function<long(void *, size_t)> &read, FileRef *out)
{
    {
        Lock hold(mu_);
        if (!held(pool))
            return false;
    }
    FileRef f = *out;
    if (!seal_file(storage_, pool, read, &f)) /* not under the lock: it takes a while */
        return false;
    Lock hold(mu_);
    sealing_[pool].insert(f.blob);
    *out = f;
    return true;
}

bool Peer::want_file(const std::string &pool, const std::string &blob)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !h->replica->blobs().count(blob))
        return false;
    h->want.insert(blob);
    h->next_files = 0;
    return true;
}

bool Peer::have_file(const std::string &pool, const std::string &blob)
{
    Lock hold(mu_);
    return held(pool) && whole_file(storage_, pool, blob);
}

bool Peer::keeps(Held &h)
{
    return h.keep == 1 || (h.keep == -1 && (opt_.always_seeds || auth(h)));
}

bool Peer::keeps_files(const std::string &pool)
{
    Lock hold(mu_);
    Held *h = held(pool);
    return h && keeps(*h);
}

void Peer::keep_files(const std::string &pool, bool on)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h)
        return;
    h->keep = on;
    h->next_files = 0;
    save(pool);
}

/* Fetch what we keep or were asked for, hand over what is ours and nobody has, and drop what no message carries now. A round
 * moves only so many chunks, so one big file doesn't hold up everything else. */
void Peer::files_round(const std::string &pool)
{
    struct Get {
        std::string blob;
        int64_t size;
    };
    std::vector<Get> get;
    std::vector<std::string> give;
    std::vector<Remote> seeders;
    {
        Lock hold(mu_);
        Held *h = held(pool);
        if (!h || !storage_ || opt_.admin_only || now() < h->next_files)
            return;
        h->next_files = now() + opt_.files_ms;
        const auto &blobs = h->replica->blobs();
        for (const std::string &b : kept_files(storage_, pool))
            if (!blobs.count(b) && !sealing_[pool].count(b)) {
                remove_file(storage_, pool, b);
                h->give.erase(b);
                h->want.erase(b);
            }
        bool all = keeps(*h);
        for (const auto &[blob, ref] : blobs) {
            if (!all && !h->want.count(blob))
                continue;
            if (whole_file(storage_, pool, blob))
                h->want.erase(blob);
            else
                get.push_back({ blob, ref.size });
        }
        give.assign(h->give.begin(), h->give.end());
        seeders = peers_of(*h);
        std::shuffle(seeders.begin(), seeders.end(), rng_);
        std::stable_partition(seeders.begin(), seeders.end(), [](const Remote &r) { return r.node; });
    }
    if (seeders.empty())
        return;
    size_t budget = opt_.chunks_per_round;
    std::string base = "/pool/v1/" + pool + "/files/";

    for (const std::string &blob : give) {
        std::string manifest;
        if (!budget || !get_manifest(storage_, pool, blob, &manifest))
            continue;
        for (const Remote &to : seeders) {
            std::string reply, want;
            if (net_.call(to, "POST", base + blob, manifest, &reply) != 200 || !json_get_raw(reply, "want", &want))
                continue; /* it may not have the message yet */
            std::vector<std::string> wanted = json_items(want);
            if (wanted.empty()) {
                Lock hold(mu_);
                if (Held *h = held(pool)) {
                    h->give.erase(blob);
                    save(pool);
                }
                break;
            }
            for (const std::string &n : wanted) {
                std::string data, ignored;
                if (!budget || n.size() > 6 || n.find_first_not_of("0123456789") != std::string::npos ||
                    !get_chunk(storage_, pool, blob, std::stoul(n), &data) ||
                    net_.call(to, "POST", base + blob + "/" + n, data, &ignored) != 200)
                    break;
                budget--;
            }
            break;
        }
    }

    for (const Get &g : get) {
        if (!budget)
            break;
        std::vector<size_t> missing;
        if (!missing_chunks(storage_, pool, g.blob, &missing)) {
            for (const Remote &from : seeders) {
                std::string reply;
                if (net_.call(from, "GET", base + g.blob, "", &reply) == 200 &&
                    put_manifest(storage_, pool, g.blob, g.size, reply))
                    break;
            }
            if (!missing_chunks(storage_, pool, g.blob, &missing))
                continue;
        }
        if (missing.size() > budget)
            missing.resize(budget);
        budget -= missing.size();
        /* from several seeders at once; a chunk one doesn't have, or gets wrong, is asked of the next */
        size_t ways = std::min({ (size_t)opt_.sources, seeders.size(), missing.size() });
        auto work = [&](size_t first) {
            size_t at = first;
            for (size_t i = first; i < missing.size(); i += ways)
                for (size_t tried = 0; tried < seeders.size(); tried++, at++) {
                    std::string reply;
                    int got = net_.call(seeders[at % seeders.size()], "GET", base + g.blob + "/" + std::to_string(missing[i]), "", &reply);
                    if (got == 200 &&
                        put_chunk(storage_, pool, g.blob, missing[i], reply))
                        break;
                    else if (!reply.empty() && got == 200) { /* what it sent isn't the chunk: tell it, to check its copy */
                        std::string ignored;
                        net_.call(seeders[at % seeders.size()], "POST", "/pool/v1/" + pool + "/bad",
                                  "{\"blob\":\"" + g.blob + "\",\"n\":" + std::to_string(missing[i]) + "}", &ignored);
                    }
                }
        };
        std::vector<std::thread> threads;
        for (size_t i = 1; i < ways; i++)
            threads.emplace_back(work, i);
        if (ways)
            work(0);
        for (std::thread &t : threads)
            t.join();
    }
}

void Peer::tick()
{
    for (const std::string &pool : pools()) {
        maintain(pool);
        flush(pool);
        bool due = false;
        {
            Lock hold(mu_);
            Held *h = held(pool);
            due = h && now() >= h->next_sync;
        }
        if (due)
            sync(pool);
        files_round(pool);
    }
}

} // namespace puddle::pool
