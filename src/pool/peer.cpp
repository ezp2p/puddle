#include "pool/peer.hpp"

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

using Lock = std::lock_guard<std::recursive_mutex>;

static std::string item(const Event &e)
{
    return "{\"event\":" + e.text + ",\"sig\":" + json_str(e.sig) + "}";
}

static std::string key_json(const Key &k)
{
    return "\"" + b64(k.data(), 32) + "\"";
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
            Held &h = p->pools_[key];
            h.replica = std::make_unique<Replica>(key, p->store_);
            if (json_get_raw(rec, "seeders", &boot))
                for (const std::string &s : json_items(boot)) {
                    Remote r;
                    if (remote_parse(s, &r))
                        h.boot.push_back(r);
                }
            return 0;
        },
        this);
}

void Peer::save(const std::string &pool)
{
    Held *h = held(pool);
    if (!h || !storage_)
        return;
    std::string rec = "{\"seeders\":[";
    for (size_t i = 0; i < h->boot.size(); i++)
        rec += (i ? "," : "") + remote_json(h->boot[i]);
    rec += "]}";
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

Took Peer::take(Held &h, const std::string &text, const std::string &sig, const std::string &from, bool gossip)
{
    Event e;
    if (!parse_event(text, sig, &e) || e.ts > now() + AHEAD_MS)
        return Took::Refused;
    Took t = h.replica->add(text, sig);
    if (t == Took::New && gossip && seeding(h))
        spread(h, e.id, from);
    return t;
}

/* A batch, in whatever order: what has to wait for another in it is tried again. How many were new. */
size_t Peer::take_all(Held &h, const std::vector<std::string> &items, const std::string &from, bool gossip)
{
    std::vector<std::pair<std::string, std::string>> wait;
    for (const std::string &it : items) {
        std::string text, sig;
        if (json_get_raw(it, "event", &text) && json_get(it, "sig", &sig))
            wait.emplace_back(text, sig);
    }
    size_t taken = 0;
    for (bool more = true; more;) {
        more = false;
        for (auto it = wait.begin(); it != wait.end();) {
            Took t = take(h, it->first, it->second, from, gossip);
            if (t == Took::Later) {
                ++it;
                continue;
            }
            taken += t == Took::New;
            more = more || t == Took::New;
            it = wait.erase(it);
        }
    }
    return taken;
}

bool Peer::publish(Held &h, const std::string &log, const std::string &type, const std::string &fields, int64_t ts,
                   std::string *id)
{
    std::string text = build_event(type, h.replica->id(), log, me_.id, ts, fields);
    std::string sig = sign_text(me_, EVENT_DOMAIN, text);
    if (sig.empty() || h.replica->add(text, sig) != Took::New)
        return false;
    std::string eid = sha256_hex(text);
    if (id)
        *id = eid;
    spread(h, eid, me_.id);
    return true;
}

std::string Peer::create(const std::string &name, const std::string &first_channel)
{
    Lock hold(mu_);
    if (name.empty() || name.size() > NAME_MAX_BYTES || !me_.chain)
        return "";
    int64_t ts = stamp();
    std::string nonce = random_hex(16), pool = pool_id(me_.id, ts, nonce);
    Held h;
    h.replica = std::make_unique<Replica>(pool, store_);
    if (!publish(h, pool, "pool.create",
                 ",\"name\":" + json_str(name) + ",\"nonce\":\"" + nonce + "\",\"chain\":" + json_str(me_.chain()), ts, nullptr))
        return "";
    pools_.emplace(pool, std::move(h));
    save(pool);
    add_channel(pool, first_channel);
    return pool;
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
    if (type != "member.leave" && type != "member.keys" && type != "seeder.on" && type != "seeder.off" && !m->second.auth)
        return false;
    return publish(*h, pool, type, fields, stamp(h->replica->latest_admin()), nullptr);
}

bool Peer::add_channel(const std::string &pool, const std::string &name)
{
    Lock hold(mu_);
    if (name.empty() || name.size() > NAME_MAX_BYTES || !held(pool))
        return false;
    int64_t ts = stamp(held(pool)->replica->latest_admin());
    std::string nonce = random_hex(16);
    const State &s = held(pool)->replica->state();
    auto m = s.members.find(me_.id);
    if (m == s.members.end() || !m->second.auth)
        return false;
    return publish(*held(pool), pool, "channel.create",
                   ",\"channel\":\"" + channel_id(pool, ts, nonce) + "\",\"nonce\":\"" + nonce + "\",\"name\":" + json_str(name),
                   ts, nullptr);
}

bool Peer::add_node(const std::string &pool, const Key &sign, const Key &seal, const std::string &address)
{
    return act(pool, "node.add",
               ",\"node\":\"" + node_id(sign) + "\",\"key\":" + key_json(sign) + ",\"seal\":" + key_json(seal) +
                   ",\"address\":" + json_str(address));
}

bool Peer::seed(const std::string &pool, const std::string &address)
{
    if (address.size() > 200)
        return false;
    return address.empty() ? act(pool, "seeder.off", "") : act(pool, "seeder.on", ",\"address\":" + json_str(address));
}

bool Peer::message(const std::string &pool, const std::string &channel, const std::string &body, const std::string &ref,
                   std::string *id)
{
    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || body.empty() || body.size() > BODY_MAX_BYTES || !h->replica->welcome(me_.id) ||
        !h->replica->state().channels.count(channel))
        return false;
    std::string fields = ",\"body\":" + json_str(body);
    if (!ref.empty())
        fields += ",\"ref\":" + json_str(ref);
    return publish(*h, channel, "message", fields, stamp(h->replica->latest_admin()), id);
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
               ",\"nonce\":\"" + random_hex(16) + "\"}";
    l.invite_sig = sign_text(me_, INVITE_DOMAIN, l.invite);
    return l.invite_sig.empty() ? "" : format_link(l);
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
        text = build_event("member.join", l.pool, l.pool, me_.id, stamp(invited),
                           ",\"chain\":" + json_str(me_.chain()) + ",\"invite\":" + l.invite +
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
    if (storage_)
        puddle_record_remove(storage_, COLLECTION, pool.c_str());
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
            std::string text = build_event("member.keys", pool, pool, me_.id, stamp(h.replica->latest_admin()), ",\"chain\":" + json_str(chain));
            std::string sig = sign_text(me_, EVENT_DOMAIN, text);
            if (h.replica->add(text, sig) == Took::New)
                out.push_back({ pool, "{\"chain\":" + json_str(chain) + ",\"event\":" + text + ",\"sig\":" + json_str(sig) + "}", to });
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

Answer Peer::handle(const std::string &sender, const std::string &method, const std::string &path, const std::string &body)
{
    Answer a;
    size_t slash = path.find('/');
    if (slash == std::string::npos)
        return a;
    std::string pool = path.substr(0, slash), rest = path.substr(slash + 1);

    Lock hold(mu_);
    Held *h = held(pool);
    if (!h || !seeding(*h))
        return a;
    Replica &r = *h->replica;

    if (method == "POST" && rest == "join") {
        std::string text, sig;
        Event e;
        if (!json_get_raw(body, "event", &text) || !json_get(body, "sig", &sig) || !parse_event(text, sig, &e) ||
            (e.type != "member.join" && e.type != "member.keys") || e.sender != sender || e.log != pool)
            return a;
        /* only what would count is kept: an invite used up or run out leaves nothing behind */
        if (e.type == "member.keys" && !r.state().members.count(sender))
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
        Took t = take(*h, text, sig, sender, true);
        if ((t != Took::New && t != Took::Had) || !r.welcome(sender))
            return a;
        a.status = 200;
        a.body = "{}";
        return a;
    }

    if (!r.welcome(sender))
        return a;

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
        {
            Lock hold(mu_);
            Held *h = held(pool);
            if (!h)
                return false;
            taken = take_all(*h, json_items(events), from.id, false);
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

    /* a newcomer knows one seeder until the admin log names the others: ask more of them now */
    if (!seeds && sources.size() < (size_t)opt_.sources) {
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
        if (log == pool)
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

void Peer::tick()
{
    for (const std::string &pool : pools()) {
        flush(pool);
        bool due = false;
        {
            Lock hold(mu_);
            Held *h = held(pool);
            due = h && now() >= h->next_sync;
        }
        if (due)
            sync(pool);
    }
}

} // namespace puddle::pool
