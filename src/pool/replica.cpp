#include "pool/replica.hpp"

#include "base/log.h"

#include <algorithm>
#include <cstdint>

namespace puddle::pool {

static constexpr int64_t DAY_MS = 86400000;
static constexpr int VOID_PASSES = 32;

static bool hex64(const std::string &s)
{
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

/* sealed content: there, and under a key that is named */
static bool sealed(const Event &e)
{
    return !e.get("enc").empty() && hex64(e.get("k"));
}

/* a message's "blobs": the files it carries, by id and size */
static bool blobs_of(const Event &e, std::vector<std::pair<std::string, int64_t>> *out)
{
    std::string list;
    if (!json_get_raw(e.text, "blobs", &list))
        return true;
    std::vector<std::string> items = json_items(list);
    if (items.size() > FILES_MAX)
        return false;
    for (const std::string &b : items) {
        std::string id;
        int64_t size = 0;
        if (!json_get(b, "id", &id) || !json_get_int(b, "size", &size) || !hex64(id) || size <= 0 || size > FILE_MAX)
            return false;
        out->emplace_back(id, size);
    }
    return true;
}

static std::string chain_of(const Event &e)
{
    return e.get("chain");
}

Replica::Replica(std::string pool, puddle_store *store) : pool_(std::move(pool)), store_(store)
{
    if (!store_)
        return;
    /* the admin log first: it says who signed and which channels there are */
    std::set<std::string> done;
    std::vector<std::string> todo{ pool_ };
    while (!todo.empty()) {
        std::string log = todo.back();
        todo.pop_back();
        if (!done.insert(log).second)
            continue;
        puddle_event_list l = {};
        char err[200] = "";
        if (puddle_store_tail(store_, log.c_str(), SIZE_MAX / 2, &l, err, sizeof err) != 0) {
            puddle_log(PUDDLE_LOG_WARN, "pool %.12s: cannot read a log: %s", pool_.c_str(), err);
            continue;
        }
        std::vector<std::pair<std::string, std::string>> wait;
        for (size_t i = 0; i < l.count; i++)
            wait.emplace_back(std::string(l.items[i].event, l.items[i].event_len), l.items[i].sig ? l.items[i].sig : "");
        puddle_event_list_free(&l);
        puddle_store *keep = store_;
        store_ = nullptr; /* it is on disk already */
        for (bool more = true; more;) {
            more = false;
            for (auto it = wait.begin(); it != wait.end();) {
                if (add(it->first, it->second) == Took::Later) {
                    ++it;
                    continue;
                }
                it = wait.erase(it);
                more = true;
            }
        }
        store_ = keep;
        for (const std::string &c : channels_seen_)
            if (!done.count(c))
                todo.push_back(c);
    }
}

bool Replica::learn(const std::string &member, const std::string &chain)
{
    Keys k;
    if (!chain_keys(chain, member, &k.all, &k.encryption, &k.seq))
        return false;
    k.chain = chain;
    auto it = keys_.find(member);
    if (it == keys_.end() || it->second.seq < k.seq)
        keys_[member] = std::move(k);
    return true;
}

Took Replica::judge(Event &e)
{
    bool admin = e.log == pool_;
    bool brings_chain = e.type == "pool.create" || e.type == "member.join" || e.type == "member.keys";
    std::vector<Key> keys;
    if (brings_chain) {
        Key enc;
        uint64_t seq;
        if (!admin || !chain_keys(chain_of(e), e.sender, &keys, &enc, &seq))
            return Took::Refused;
    } else {
        auto it = keys_.find(e.sender);
        if (it == keys_.end())
            return Took::Later;
        keys = it->second.all;
    }
    if (!verify_text(keys, EVENT_DOMAIN, e.text, e.sig))
        return Took::Refused;

    if (admin) {
        static const char *const kinds[] = { "pool.create",  "pool.rename",    "member.join",    "member.keys",    "member.leave",
                                             "member.remove", "member.ban",    "member.unban",   "auth.add",       "auth.remove",
                                             "channel.create", "channel.rename", "channel.delete", "seeder.on",    "seeder.off",
                                             "node.add",      "node.remove",    "key.new",        "key.grant",
                                             "founder.offer", "founder.withdraw", "founder.accept" };
        if (std::none_of(std::begin(kinds), std::end(kinds), [&](const char *k) { return e.type == k; }))
            return Took::Refused;
        /* what it follows has to be here first */
        std::string seen, invite_seen;
        e.seen.clear();
        if (json_get_raw(e.text, "seen", &seen)) {
            std::vector<std::string> items = json_items(seen);
            if (items.size() > SEEN_MAX)
                return Took::Refused;
            for (const std::string &s : items) {
                if (s.size() != 66 || !hex64(s.substr(1, 64)))
                    return Took::Refused;
                e.seen.push_back(s.substr(1, 64));
            }
        }
        if (e.seen.empty() != (e.type == "pool.create"))
            return Took::Refused;
        for (const std::string &s : e.seen) {
            auto it = events_.find(s);
            if (it == events_.end())
                return Took::Later;
            if (it->second.log != pool_)
                return Took::Refused;
        }
        if (e.type == "pool.create") {
            std::string founders;
            if (pool_id(e.sender, e.ts, e.get("nonce")) != pool_ || !sealed(e))
                return Took::Refused;
            if (json_get_raw(e.text, "founders", &founders)) {
                std::vector<std::string> items = json_items(founders);
                if (items.size() > FOUNDERS_MAX)
                    return Took::Refused;
                for (const std::string &f : items)
                    if (f.size() != PP_ID_LEN + 2 || !pp_id_valid(f.substr(1, PP_ID_LEN).c_str()))
                        return Took::Refused;
            }
        } else if (e.type == "member.join") {
            std::string invite, by, pool, sig = e.get("invite_sig");
            if (!json_get_raw(e.text, "invite", &invite) || !json_get(invite, "by", &by) || !json_get(invite, "pool", &pool) ||
                pool != pool_ || !json_get_raw(invite, "seen", &invite_seen) || invite_seen != seen)
                return Took::Refused; /* a join follows what its invite had seen, so it can't be dated past a removal */
            auto it = keys_.find(by);
            if (it == keys_.end())
                return Took::Later;
            if (!verify_text(it->second.all, INVITE_DOMAIN, invite, sig))
                return Took::Refused;
        } else if (e.type == "channel.create") {
            if (e.get("channel") != channel_id(pool_, e.ts, e.get("nonce")) || !sealed(e))
                return Took::Refused;
        } else if (e.type == "pool.rename" || e.type == "channel.rename") {
            if (!sealed(e))
                return Took::Refused;
        } else if (e.type == "founder.withdraw" || e.type == "founder.accept") {
            if (!hex64(e.get("offer")))
                return Took::Refused;
            if (!events_.count(e.get("offer")))
                return Took::Later;
        } else if (e.type == "key.new") {
            std::string prev;
            if (!hex64(e.get("k")) || (json_get_raw(e.text, "prev", &prev) && json_items(prev).size() > PREV_MAX))
                return Took::Refused;
        } else if (e.type == "key.grant") {
            std::string to;
            if (!hex64(e.get("k")) || !json_get_raw(e.text, "to", &to) || json_items(to).size() > GRANT_MAX)
                return Took::Refused;
        }
        if (brings_chain && !learn(e.sender, chain_of(e)))
            return Took::Refused;
        if (e.type == "channel.create")
            channels_seen_.insert(e.get("channel"));
        return Took::New;
    }

    if (e.type != "message" && e.type != "redact")
        return Took::Refused;
    if (!channels_seen_.count(e.log))
        return Took::Later;
    if (e.type == "message") {
        std::vector<std::pair<std::string, int64_t>> blobs;
        if (!sealed(e) || !blobs_of(e, &blobs))
            return Took::Refused;
    } else {
        taken_back_[e.get("ref")].push_back(e.sender);
    }
    return Took::New;
}

Took Replica::add(const std::string &text, const std::string &sig)
{
    Event e;
    if (!parse_event(text, sig, &e) || e.pool != pool_)
        return Took::Refused;
    if (events_.count(e.id))
        return Took::Had;
    Took t = judge(e);
    if (t != Took::New)
        return t;
    if (store_) {
        char id[PUDDLE_ID_HEX + 1], err[200] = "";
        if (puddle_store_append(store_, e.log.c_str(), e.text.data(), e.text.size(), e.sig.c_str(), 0, id, err, sizeof err) < 0) {
            puddle_log(PUDDLE_LOG_WARN, "pool %.12s: cannot keep an event: %s", pool_.c_str(), err);
            return Took::Refused;
        }
    }
    logs_[e.log].emplace(e.ts, e.id);
    days_.clear();
    blobs_known_ = false;
    if (e.log == pool_) {
        dirty_ = true;
        for (const std::string &s : e.seen)
            heads_.erase(s);
        heads_.insert(e.id);
    }
    std::string id = e.id;
    events_.emplace(std::move(id), std::move(e));
    return Took::New;
}

std::set<std::string> Replica::ancestors(const std::string &event_id) const
{
    std::set<std::string> out;
    std::vector<const std::string *> todo;
    auto it = events_.find(event_id);
    if (it != events_.end())
        for (const std::string &s : it->second.seen)
            todo.push_back(&s);
    while (!todo.empty()) {
        const std::string &id = *todo.back();
        todo.pop_back();
        if (!out.insert(id).second)
            continue;
        auto e = events_.find(id);
        if (e != events_.end())
            for (const std::string &s : e->second.seen)
                todo.push_back(&s);
    }
    return out;
}

/* Only an Auth Puddle may. */
static bool auth_only(const std::string &type)
{
    return type != "pool.create" && type != "member.join" && type != "member.leave" && type != "member.keys" &&
           type != "seeder.on" && type != "seeder.off" && type != "founder.accept";
}

/* The admin log, folded so that every event comes after those it follows, and otherwise in (ts, id) order: an event counts
 * if its sender could do that at that point.
 *
 * An event that doesn't follow a removal, and isn't followed by it, was made without knowing of it, or dated as if it was. So
 * when someone is removed, banned or stops being an Auth Puddle, what they did as one that whoever removed them had not
 * seen is undone, with the joins their invites let in. That is worked out again until it stays the same: who is above whom
 * (Rank) keeps two from undoing each other. */
void Replica::fold()
{
    /* the order */
    std::vector<const Event *> order;
    {
        std::map<std::string, size_t> waiting;
        std::map<std::string, std::vector<std::string>> after;
        std::set<std::pair<int64_t, std::string>> ready;
        for (const auto &[ts, id] : logs_[pool_]) {
            const Event &e = events_.at(id);
            waiting[id] = e.seen.size();
            for (const std::string &s : e.seen)
                after[s].push_back(id);
            if (e.seen.empty())
                ready.emplace(ts, id);
        }
        while (!ready.empty()) {
            std::string id = ready.begin()->second;
            ready.erase(ready.begin());
            order.push_back(&events_.at(id));
            for (const std::string &next : after[id])
                if (!--waiting[next])
                    ready.emplace(events_.at(next).ts, next);
        }
    }

    struct Removal {
        std::string event, who;
        bool by_another;
    };
    std::set<std::string> voided;
    for (int pass = 0; pass < VOID_PASSES; pass++) {
        State s;
        std::vector<Removal> removals;
        std::vector<std::string> exits;
        std::map<std::string, int> invite_used;
        std::set<std::string> seated; /* founders who have joined: leaving gives it up */
        std::map<std::string, Offer> offered; /* every offer that counted, by its event */
        std::map<std::string, std::vector<std::string>> closers; /* founder -> their offers and withdrawals */
        uint32_t appointed = 0;
        auto find = [&](const std::string &id) -> Member * {
            auto it = s.members.find(id);
            return it == s.members.end() ? nullptr : &it->second;
        };
        auto enter = [&](const std::string &id, int64_t ts) -> Member & {
            Member &m = s.members[id];
            m.in = true;
            m.spans.emplace_back(ts, INT64_MAX);
            return m;
        };
        auto exit_pool = [&](Member &m, const Event &e) {
            if (m.in) {
                m.spans.back().second = e.ts;
                exits.push_back(e.id);
            }
            m.in = m.auth = m.founder = false;
            m.address.clear();
        };
        auto auths = [&] {
            return std::count_if(s.members.begin(), s.members.end(), [](const auto &p) { return p.second.auth; });
        };
        auto words = [&](const Event &e) {
            return Sealed{ e.get("enc"), e.get("k"), e.log, e.sender, e.ts };
        };

        for (const Event *ev : order) {
            const Event &e = *ev;
            const std::string &t = e.type;
            if (voided.count(e.id))
                continue;
            if (t == "pool.create") {
                if (!s.creator.empty())
                    continue;
                s.creator = e.sender;
                s.name = words(e);
                Member &creator = enter(e.sender, e.ts);
                creator.auth = creator.founder = true;
                s.founders.insert(e.sender);
                seated.insert(e.sender);
                std::string founders;
                if (json_get_raw(e.text, "founders", &founders))
                    for (const std::string &f : json_items(founders))
                        s.founders.insert(f.substr(1, f.size() - 2));
                s.keys.push_back({ e.id, e.get("k"), {}, e.sender, e.ts });
                continue;
            }
            if (s.creator.empty())
                continue;
            Member *me = find(e.sender);
            if (t == "member.join") {
                std::string invite, by, nonce;
                int64_t expires = 0, uses = 0;
                json_get_raw(e.text, "invite", &invite);
                json_get(invite, "by", &by);
                json_get(invite, "nonce", &nonce);
                json_get_int(invite, "expires", &expires);
                json_get_int(invite, "uses", &uses);
                Member *inviter = find(by);
                if (!inviter || !inviter->auth || (me && (me->in || me->banned)) || (expires && e.ts > expires) ||
                    (uses && invite_used[nonce] >= uses))
                    continue;
                invite_used[nonce]++;
                Member &joined = enter(e.sender, e.ts);
                joined.holds.clear();
                json_get(invite, "k", &joined.holds);
                if (s.founders.count(e.sender) && seated.insert(e.sender).second) {
                    joined.auth = joined.founder = true;
                    joined.rank.clear();
                }
                continue;
            }
            if (!me || !me->in || (auth_only(t) && !me->auth))
                continue;
            if (t == "founder.accept") {
                /* it stands unless whoever takes it up had seen it withdrawn, or another offer made in its place. So the old
                 * founder can't take it back by dating something earlier: that is undone below, as for a removal */
                auto o = offered.find(e.get("offer"));
                if (o == offered.end() || o->second.to != e.sender || me->founder)
                    continue;
                Member *from = find(o->second.from);
                if (!from || !from->founder)
                    continue;
                std::set<std::string> knew = ancestors(e.id);
                const std::vector<std::string> &later = closers[o->second.from];
                if (!knew.count(o->first) || std::any_of(later.begin(), later.end(), [&](const std::string &x) {
                        return x != o->first && knew.count(x) && ancestors(x).count(o->first);
                    }))
                    continue;
                from->founder = false; /* still an Auth Puddle, now below the founders */
                from->rank = { ++appointed };
                me->founder = me->auth = true;
                me->rank.clear();
                s.founders.erase(o->second.from);
                s.founders.insert(e.sender);
                seated.insert(e.sender);
                s.offers.erase(o->second.from);
                s.offers.erase(e.sender);
                removals.push_back({ e.id, o->second.from, false });
                continue;
            }
            std::string who = e.get("member");
            Member *target = who.empty() ? nullptr : find(who);
            /* over an Auth Puddle only from above; nobody is above a founder */
            bool over = target && who != e.sender && !target->founder && (!target->auth || me->rank < target->rank);
            if (t == "member.leave") {
                if (!me->auth || auths() > 1) { /* the last Auth Puddle stays */
                    if (me->auth)
                        removals.push_back({ e.id, e.sender, false });
                    exit_pool(*me, e);
                }
            } else if (t == "founder.offer") {
                if (me->founder && target && target->in && !target->founder) {
                    offered[e.id] = { e.id, e.sender, who };
                    closers[e.sender].push_back(e.id);
                    s.offers[e.sender] = offered[e.id];
                }
            } else if (t == "founder.withdraw") {
                if (me->founder) {
                    closers[e.sender].push_back(e.id);
                    auto open = s.offers.find(e.sender);
                    if (open != s.offers.end() && open->second.event == e.get("offer"))
                        s.offers.erase(open);
                }
            } else if (t == "seeder.on") {
                me->address = e.get("address");
            } else if (t == "seeder.off") {
                me->address.clear();
            } else if (t == "pool.rename") {
                s.name = words(e);
            } else if (t == "member.remove" || t == "member.ban") {
                if (over) {
                    if (target->auth)
                        removals.push_back({ e.id, who, true });
                    exit_pool(*target, e);
                    if (t == "member.ban") {
                        target->banned = true;
                        target->ban_rank = me->rank;
                    }
                }
            } else if (t == "member.unban") {
                if (target && target->banned && !(target->ban_rank < me->rank))
                    target->banned = false;
            } else if (t == "auth.add") {
                if (target && target->in && !target->auth) {
                    target->auth = true;
                    target->rank = me->rank;
                    target->rank.push_back(++appointed);
                }
            } else if (t == "auth.remove") {
                if (target && target->auth && auths() > 1 && (over || (who == e.sender && !target->founder))) {
                    target->auth = false;
                    removals.push_back({ e.id, who, who != e.sender });
                }
            } else if (t == "channel.create") {
                s.channels[e.get("channel")] = words(e);
            } else if (t == "channel.rename") {
                auto it = s.channels.find(e.get("channel"));
                if (it != s.channels.end())
                    it->second = words(e);
            } else if (t == "channel.delete") {
                s.channels.erase(e.get("channel"));
            } else if (t == "node.add") {
                Remote r;
                r.node = true;
                r.id = e.get("node");
                r.address = e.get("address");
                if (unb64_key(e.get("key"), &r.sign) && unb64_key(e.get("seal"), &r.seal) && node_id(r.sign) == r.id)
                    s.nodes[r.id] = r;
            } else if (t == "node.remove") {
                s.nodes.erase(e.get("node"));
            } else if (t == "key.new") {
                Epoch k{ e.id, e.get("k"), {}, e.sender, e.ts };
                std::string prev;
                if (json_get_raw(e.text, "prev", &prev))
                    for (const std::string &p : json_items(prev)) {
                        std::string kid, enc;
                        if (json_get(p, "k", &kid) && json_get(p, "enc", &enc))
                            k.prev.emplace_back(kid, enc);
                    }
                s.keys.push_back(std::move(k));
            } else if (t == "key.grant") {
                std::string to;
                json_get_raw(e.text, "to", &to);
                for (const std::string &g : json_items(to)) {
                    Grant gr{ e.get("k"), "", "", 0 };
                    if (json_get(g, "id", &gr.member) && json_get(g, "box", &gr.box) && json_get_int(g, "seq", &gr.seq))
                        s.grants.push_back(std::move(gr));
                }
            }
        }

        for (auto it = s.offers.begin(); it != s.offers.end();) {
            auto from = s.members.find(it->second.from), to = s.members.find(it->second.to);
            bool live = from != s.members.end() && from->second.founder && to != s.members.end() && to->second.in;
            it = live ? std::next(it) : s.offers.erase(it);
        }

        std::set<std::string> undo;
        for (const Removal &r : removals) {
            std::set<std::string> before = ancestors(r.event), later{ r.event };
            for (const Event *e : order) {
                if (std::any_of(e->seen.begin(), e->seen.end(), [&](const std::string &p) { return later.count(p); })) {
                    later.insert(e->id);
                    continue;
                }
                if (later.count(e->id) || before.count(e->id))
                    continue;
                bool theirs = e->sender == r.who && auth_only(e->type);
                if (!theirs && r.by_another && e->type == "member.join") {
                    std::string invite, by;
                    theirs = json_get_raw(e->text, "invite", &invite) && json_get(invite, "by", &by) && by == r.who;
                }
                if (theirs)
                    undo.insert(e->id);
            }
        }
        if (undo == voided || pass == VOID_PASSES - 1) {
            if (!s.keys.empty() && !exits.empty()) {
                std::set<std::string> knew = ancestors(s.keys.back().event);
                s.stale_key = std::any_of(exits.begin(), exits.end(), [&](const std::string &x) { return !knew.count(x); });
            }
            state_ = std::move(s);
            break;
        }
        voided = std::move(undo);
    }
    dirty_ = false;
}

const State &Replica::state()
{
    if (dirty_)
        fold();
    return state_;
}

int64_t Replica::latest_admin() const
{
    auto it = logs_.find(pool_);
    return it == logs_.end() || it->second.empty() ? 0 : it->second.rbegin()->first;
}

const Event *Replica::event(const std::string &id) const
{
    auto it = events_.find(id);
    return it == events_.end() ? nullptr : &it->second;
}

bool Replica::welcome(const std::string &id)
{
    const State &s = state();
    if (s.nodes.count(id))
        return true;
    auto it = s.members.find(id);
    return it != s.members.end() && it->second.in;
}

bool Replica::current_key(const std::string &id, Key *out)
{
    const State &s = state();
    auto n = s.nodes.find(id);
    if (n != s.nodes.end()) {
        *out = n->second.sign;
        return true;
    }
    auto it = keys_.find(id);
    if (!welcome(id) || it == keys_.end())
        return false;
    *out = it->second.all.back();
    return true;
}

bool Replica::seeder(const std::string &id, Remote *out)
{
    const State &s = state();
    auto n = s.nodes.find(id);
    if (n != s.nodes.end()) {
        *out = n->second;
        return true;
    }
    auto m = s.members.find(id);
    auto k = keys_.find(id);
    if (m == s.members.end() || !m->second.in || m->second.address.empty() || k == keys_.end())
        return false;
    *out = Remote{ id, m->second.address, k->second.all.back(), k->second.encryption, false };
    return true;
}

std::vector<Remote> Replica::seeders(const std::string &self)
{
    std::vector<Remote> out;
    const State &s = state();
    for (const auto &[id, r] : s.nodes)
        if (id != self)
            out.push_back(r);
    for (const auto &[id, m] : s.members) {
        Remote r;
        if (id != self && !m.address.empty() && seeder(id, &r))
            out.push_back(r);
    }
    return out;
}

bool Replica::servable(const Event &e)
{
    if (e.log == pool_)
        return true;
    const State &s = state();
    auto m = s.members.find(e.sender);
    if (m == s.members.end() ||
        std::none_of(m->second.spans.begin(), m->second.spans.end(),
                     [&](const auto &span) { return e.ts >= span.first && e.ts < span.second; }))
        return false;
    if (e.type != "message")
        return true;
    auto t = taken_back_.find(e.id);
    if (t == taken_back_.end())
        return true;
    for (const std::string &who : t->second) { /* by its author, or an Auth Puddle */
        auto w = s.members.find(who);
        if (who == e.sender || (w != s.members.end() && w->second.auth))
            return false;
    }
    return true;
}

std::vector<const Event *> Replica::log(const std::string &log_id)
{
    std::vector<const Event *> out;
    auto it = logs_.find(log_id);
    if (it == logs_.end() || (log_id != pool_ && !state().channels.count(log_id)))
        return out;
    for (const auto &[ts, id] : it->second) {
        const Event &e = events_.at(id);
        if (servable(e))
            out.push_back(&e);
    }
    return out;
}

std::vector<std::string> Replica::logs()
{
    std::vector<std::string> out{ pool_ };
    for (const auto &[id, name] : state().channels)
        out.push_back(id);
    return out;
}

std::vector<const Event *> Replica::day(const std::string &log_id, int64_t day)
{
    std::vector<const Event *> out;
    for (const Event *e : log(log_id))
        if (e->ts / DAY_MS == day)
            out.push_back(e);
    return out;
}

std::vector<Day> Replica::days(const std::string &log_id)
{
    auto kept = days_.find(log_id);
    if (kept != days_.end())
        return kept->second;
    std::map<int64_t, std::vector<std::string>> ids;
    for (const Event *e : log(log_id))
        ids[e->ts / DAY_MS].push_back(e->id);
    std::vector<Day> out;
    for (auto &[d, list] : ids) {
        std::sort(list.begin(), list.end());
        std::string all;
        for (const std::string &id : list)
            all += id + "\n";
        out.push_back({ d, list.size(), sha256_hex(all) });
    }
    if (logs_.count(log_id)) /* not for names anyone may ask about */
        days_[log_id] = out;
    return out;
}

std::string Replica::log_hash(const std::string &log_id)
{
    std::string all;
    for (const Day &d : days(log_id))
        all += std::to_string(d.day) + " " + d.hash + "\n";
    return sha256_hex(all);
}

std::vector<std::string> Replica::heads()
{
    const State &s = state();
    std::vector<std::pair<std::pair<bool, int64_t>, std::string>> all;
    for (const std::string &id : heads_) {
        const Event &e = events_.at(id);
        auto m = s.members.find(e.sender);
        all.push_back({ { m != s.members.end() && m->second.auth, e.ts }, id });
    }
    std::sort(all.rbegin(), all.rend()); /* an Auth Puddle's first, then the newest */
    std::vector<std::string> out;
    for (size_t i = 0; i < all.size() && i < SEEN_MAX; i++)
        out.push_back(all[i].second);
    return out;
}

bool Replica::encryption_key(const std::string &member, Key *out, int64_t *seq) const
{
    auto it = keys_.find(member);
    if (it == keys_.end())
        return false;
    *out = it->second.encryption;
    *seq = (int64_t)it->second.seq;
    return true;
}

const std::map<std::string, BlobRef> &Replica::blobs()
{
    if (blobs_known_)
        return blobs_;
    blobs_.clear();
    for (const auto &[channel, name] : state().channels)
        for (const Event *e : log(channel)) {
            std::vector<std::pair<std::string, int64_t>> list;
            if (e->type == "message" && blobs_of(*e, &list))
                for (const auto &[id, size] : list)
                    blobs_.emplace(id, BlobRef{ e->sender, size });
        }
    blobs_known_ = true;
    return blobs_;
}

std::string Replica::current_chain(const std::string &member) const
{
    auto it = keys_.find(member);
    return it == keys_.end() ? "" : it->second.chain;
}

} // namespace puddle::pool
