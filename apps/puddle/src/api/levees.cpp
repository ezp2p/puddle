#include "api/api.h"
#include "api/levees.h"
#include "api/request.hpp"
#include "core/account.h"
#include "core/levee.h"
#include "core/link.h"
#include "http/client.h"
#include "storage/storage.h"

#include <cstdlib>
#include <cstring>

/* The owner's Levees that seed, carry voice or keep backups (levees.h):
 *
 *   GET  /api/v1/levees                        them, with the Pools each is in
 *   POST /api/v1/levees/add {link}             bind one: claim what it offers, and relay through it if the link says so
 *   GET  /api/v1/levees/{id}                   asked how it is
 *   POST /api/v1/levees/{id}/settings {store?, copy?, copy_days?}  keep our backups there, or don't; with them, a copy
 *                                              of the history (on unless turned off; copy_days 0 = all of it)
 *   POST /api/v1/levees/{id}/relay {on}        have it relay for us (there is one relay), or stop
 *   POST /api/v1/levees/{id}/backup            back up there now
 *   POST /api/v1/levees/{id}/pools/add|remove {pool}   seed it there (and carry its voice)
 *   POST /api/v1/levees/{id}/remove            forget it; what it kept for us is deleted
 *
 * Unlike most owner routes these wait on the network: each calls the Levee it is about. */

using namespace puddle;
using namespace puddle::api;
using levees::Node;
using levees::Reply;
using pool::Peer;
using pool::Replica;

namespace {

const char *const KIND = "lagoon";
constexpr size_t EVENTS_A_REQUEST = 256 * 1024; /* of a Pool's admin log, when handing it over */

std::string record(const Node &l)
{
    return "{\"address\":" + pool::json_str(l.address) + ",\"sign\":\"" + pool::b64(l.sign.data(), 32) + "\",\"seal\":\"" +
           pool::b64(l.seal.data(), 32) + "\",\"store\":" + (l.store ? "true" : "false") + ",\"copy\":" + (l.copy ? "true" : "false") +
           ",\"copy_days\":" + std::to_string(l.copy_days) + "}";
}

bool parse(const std::string &id, const std::string &rec, Node *l)
{
    std::string sign, seal, store, copy;
    int64_t days = 0;
    l->id = id;
    l->copy = !(pool::json_get_raw(rec, "copy", &copy) && copy == "false");
    l->copy_days = pool::json_get_int(rec, "copy_days", &days) && days > 0 && days < 1000000 ? (int)days : 0;
    l->store = pool::json_get_raw(rec, "store", &store) && store == "true";
    return pool::json_get(rec, "address", &l->address) && pool::json_get(rec, "sign", &sign) && pool::json_get(rec, "seal", &seal) &&
           pool::unb64_key(sign, &l->sign) && pool::unb64_key(seal, &l->seal);
}

puddle_account *account(puddle_ctx *ctx)
{
    puddle_account *a = puddle_account_of(ctx->storage);
    if (!a)
        throw Error::internal();
    return a;
}

void keep(puddle_ctx *ctx, const Node &l)
{
    std::string rec = record(l);
    if (puddle_account_put(account(ctx), KIND, l.id.c_str(), rec.data(), rec.size()) != 0)
        throw Error::internal();
}

Reply send(puddle_ctx *ctx, const Node &l, const char *method, const std::string &path, const std::string &body)
{
    Reply out;
    puddle_address addr;
    if (puddle_address_parse(l.address.c_str(), &addr) != 0)
        return out;
    puddle_net_opts o = {};
    o.peer_pub = l.sign.data();
    o.seal_pub = l.seal.data();
    o.direct = 1; /* it is ours: nothing to gain by going round through our relay, which may be the same one */
    o.max_body = 1024 * 1024;
    o.total_timeout_s = 60;
    puddle_net_reply r = {};
    puddle_net_request(&addr, method, ("/lagoon/v1/" + path).c_str(), body.empty() ? NULL : body.data(), body.size(),
                       ctx->identity, l.id.c_str(), &o, &r);
    out.status = r.result == PUDDLE_NET_OK ? r.status : 0;
    out.refused = r.status == 404; /* what a Levee that doesn't know us says */
    if (out.status)
        out.body.assign(r.body ? r.body : "", r.body ? r.body_len : 0);
    puddle_net_reply_free(&r);
    return out;
}

std::string claim(puddle_ctx *ctx, const std::string &code)
{
    size_t len = 0;
    char *chain = puddle_identity_chain(ctx->identity, &len);
    std::string text(chain ? chain : "", chain ? len : 0);
    free(chain);
    return "{\"chain\":" + pool::json_str(text) + ",\"code\":" + pool::json_str(code) + "}";
}

} // namespace

namespace puddle::levees {

std::vector<Node> all(puddle_ctx *ctx)
{
    std::vector<Node> out;
    puddle_account *a = puddle_account_of(ctx->storage);
    if (a)
        puddle_account_each(
            a, KIND,
            [](void *user, const char *key, const char *json, size_t len) {
                Node l;
                if (parse(key, std::string(json, len), &l))
                    ((std::vector<Node> *)user)->push_back(l);
                return 0;
            },
            &out);
    return out;
}

Reply call(puddle_ctx *ctx, const Node &l, const char *method, const std::string &path, const std::string &body)
{
    Reply r = send(ctx, l, method, path, body);
    if (r.refused && send(ctx, l, "POST", "claim", claim(ctx, "")).status == 200)
        r = send(ctx, l, method, path, body);
    return r;
}

/* "levee://host[:port]?..." with the parameters of what it offers; the scheme may be left off, and no port means 443.
 * "lagoon://" is what a Lagoon gave out before it became part of Levee: its "id" is the node's. */
bool parse_link(const std::string &text, Link *out)
{
    std::string link = text;
    while (!link.empty() && (unsigned char)link.back() <= ' ')
        link.pop_back();
    while (!link.empty() && (unsigned char)link.front() <= ' ')
        link.erase(0, 1);
    const size_t scheme = link.find("://");
    const bool old = link.rfind("lagoon://", 0) == 0;
    if (scheme != std::string::npos && !old && link.rfind("levee://", 0) != 0)
        return false;
    const size_t host = scheme == std::string::npos ? 0 : scheme + 3, q = link.find('?');
    if (q == std::string::npos || q < host)
        return false;
    puddle_address a;
    if (puddle_address_parse(link.substr(host, q - host).c_str(), &a) != 0)
        return false;
    out->at.address = a.address;
    std::string id, node, sign, seal, token, k;
    for (size_t at = q + 1; at < link.size();) {
        size_t end = link.find('&', at);
        if (end == std::string::npos)
            end = link.size();
        std::string part = link.substr(at, end - at);
        size_t eq = part.find('=');
        if (eq != std::string::npos) {
            std::string name = part.substr(0, eq), value = part.substr(eq + 1);
            if (name == "id")
                id = value;
            else if (name == "node")
                node = value;
            else if (name == "key")
                sign = value;
            else if (name == "seal")
                seal = value;
            else if (name == "code")
                out->code = value;
            else if (name == "token")
                token = value;
            else if (name == "k")
                k = value;
        }
        at = end + 1;
    }
    /* a Lagoon's link names the node as "id", with or without its scheme: it has nothing of a relay's */
    const bool lagoon = old || (node.empty() && k.empty() && token.empty() && !sign.empty() && !seal.empty());
    if (lagoon)
        node = id;
    out->join = !lagoon && !id.empty() && !k.empty() && !token.empty();
    if (!node.empty()) {
        out->at.id = node;
        out->node = sign.size() == 52 && seal.size() == 52 && pp_base32_decode(sign.c_str(), out->at.sign.data(), 32) == 0 &&
                    pp_base32_decode(seal.c_str(), out->at.seal.data(), 32) == 0 && node == pool::node_id(out->at.sign);
        if (!out->node)
            return false;
    }
    return out->node || out->join;
}

} // namespace puddle::levees

namespace {

int answer(const puddle_call *c, const std::string &json)
{
    unsigned char *data = (unsigned char *)malloc(json.size());
    if (!data)
        throw Error::internal();
    memcpy(data, json.data(), json.size());
    c->blob->data = data;
    c->blob->len = json.size();
    snprintf(c->blob->mime, sizeof c->blob->mime, "application/json");
    return 200;
}

Peer &peer(const puddle_call *c)
{
    if (!c->ctx->pools)
        throw Error::notFound();
    return *(Peer *)c->ctx->pools;
}

Node one(const puddle_call *c)
{
    std::string id = puddle_param(c, "levee");
    for (const Node &l : levees::all(c->ctx))
        if (l.id == id)
            return l;
    throw Error(404, "no_levee");
}

Reply call(const puddle_call *c, const Node &l, const char *method, const std::string &path, const std::string &body = "")
{
    return levees::call(c->ctx, l, method, path, body);
}

/* whether it is the one relaying for us now */
bool relaying(const Node &l)
{
    puddle_levee_state lv;
    puddle_address a;
    return puddle_levee_current(&lv) && puddle_address_parse(l.address.c_str(), &a) == 0 && !strcmp(a.address, lv.address.address);
}

/* The Pools that list this Levee, as a seed node or a voice server. */
std::vector<std::string> listed_in(const puddle_call *c, const std::string &id)
{
    std::vector<std::string> out;
    Peer &p = peer(c);
    for (const std::string &pool : p.pools())
        p.with(pool, [&](Replica &r) {
            if (r.state().nodes.count(id) || r.state().voice.count(id))
                out.push_back(pool);
        });
    return out;
}

bool unlist(const puddle_call *c, const std::string &pool, const std::string &id)
{
    const bool node = peer(c).remove_node(pool, id), voice = peer(c).remove_voice_server(pool, id);
    return node || voice;
}

/* when we last backed up there, from the device's own note (service/levee_backup.h) */
std::string backup_note(const puddle_call *c, const std::string &id, const char *notes = "levee-backups.json")
{
    char *data = nullptr;
    size_t len = 0;
    std::string note;
    if (puddle_record_get(c->ctx->storage, "state", notes, &data, &len) == 0)
        pool::json_get_raw(std::string(data, len), id.c_str(), &note);
    free(data);
    return note;
}

std::string json(const puddle_call *c, const Node &l)
{
    std::string pools;
    for (const std::string &p : listed_in(c, l.id))
        pools += (pools.empty() ? "\"" : ",\"") + p + "\"";
    const std::string note = backup_note(c, l.id), copied = backup_note(c, l.id, "levee-copies.json");
    return "{\"id\":\"" + l.id + "\",\"address\":" + pool::json_str(l.address) + ",\"store\":" + (l.store ? "true" : "false") +
           ",\"relaying\":" + (relaying(l) ? "true" : "false") + (note.empty() ? "" : ",\"last_backup\":" + note) + ",\"copy\":" + (l.copy ? "true" : "false") +
           ",\"copy_days\":" + std::to_string(l.copy_days) + (copied.empty() ? "" : ",\"last_copy\":" + copied) + ",\"pools\":[" +
           pools + "]}";
}

int list(const puddle_call *c, puddle_jw *)
{
    std::string out;
    for (const Node &l : levees::all(c->ctx))
        out += (out.empty() ? "" : ",") + json(c, l);
    return answer(c, "{\"levees\":[" + out + "]}");
}

/* asked how it is: {..., "reachable", "status": what it says of itself} */
int get(const puddle_call *c, puddle_jw *)
{
    Node l = one(c);
    Reply r = call(c, l, "GET", "status");
    std::string out = json(c, l);
    out.pop_back();
    out += r.status == 200 && puddle_json_valid_object(r.body.data(), r.body.size()) ? ",\"reachable\":true,\"status\":" + r.body + "}"
                                                                                    : ",\"reachable\":false}";
    return answer(c, out);
}

void join_relay(const puddle_call *c, const std::string &link)
{
    char err[300] = "";
    if (!c->ctx->levee_join)
        throw Error(409, "no_levee");
    if (c->ctx->levee_join(c->ctx, link.c_str(), err, sizeof err) != 0)
        throw Error(409, "refused");
}

/* {"link"}: {"levee": it, or null for one that only relays} */
int add(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    const std::string link = b.string("link", 900);
    levees::Link parsed;
    if (!levees::parse_link(link, &parsed))
        throw Error(400, "bad_link");
    Node l = parsed.at;
    if (parsed.node) {
        for (const Node &old : levees::all(c->ctx))
            if (old.id == l.id) {
                l.store = old.store;
                l.copy = old.copy;
                l.copy_days = old.copy_days;
            }
        Reply r = send(c->ctx, l, "POST", "claim", claim(c->ctx, parsed.code));
        if (r.status != 200)
            throw r.refused ? Error(409, "refused") : Error(502, "unreachable"); /* a code used up, or another's */
        keep(c->ctx, l);
    }
    /* a link that offers to relay is taken up unless another relays for us already and this one offers more */
    if (parsed.join && (!parsed.node || !puddle_levee_current(NULL)))
        join_relay(c, link);
    return answer(c, "{\"levee\":" + (parsed.node ? json(c, l) : std::string("null")) + "}");
}

bool flag(const Body &b, const char *name)
{
    if (!b.has(name))
        throw Error(400, "bad_request");
    puddle_span f = b.raw(name);
    if (f.len == 4 && !memcmp(f.p, "true", 4))
        return true;
    if (f.len == 5 && !memcmp(f.p, "false", 5))
        return false;
    throw Error(400, "bad_request");
}

bool offers(const puddle_call *c, const Node &l, const char *what)
{
    Reply status = call(c, l, "GET", "status");
    if (status.status != 200)
        throw Error(502, "unreachable");
    std::string raw;
    return pool::json_get_raw(status.body, what, &raw) && raw == "true";
}

/* {"store"?: bool, "copy"?: bool, "copy_days"?: n} */
int settings(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Node l = one(c);
    if (!b.has("store") && !b.has("copy") && !b.has("copy_days"))
        throw Error(400, "bad_request");
    const bool store = b.has("store") ? flag(b, "store") : l.store;
    if (b.has("copy"))
        l.copy = flag(b, "copy");
    if (b.has("copy_days")) {
        int64_t days = 0;
        if (puddle_json_int64(b.raw("copy_days"), &days) != 0 || days < 0 || days >= 1000000)
            throw Error(400, "bad_request");
        l.copy_days = (int)days;
    }
    if (store && !l.store && !offers(c, l, "store"))
        throw Error(409, "not_offered");
    const bool turned_on = store && !l.store;
    l.store = store;
    keep(c->ctx, l);
    if (turned_on && c->ctx->levee_backup)
        c->ctx->levee_backup(c->ctx, l.id.c_str());
    if (c->ctx->levee_copy)
        c->ctx->levee_copy(c->ctx);
    return answer(c, json(c, l));
}

/* {"on": bool} */
int relay(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Node l = one(c);
    if (flag(b, "on")) {
        if (!relaying(l)) {
            Reply r = call(c, l, "POST", "relay", "{}");
            if (r.status == 409)
                throw Error(409, "not_offered");
            std::string link;
            if (r.status != 200 || !pool::json_get(r.body, "link", &link))
                throw Error(502, "unreachable");
            join_relay(c, link);
        }
    } else if (relaying(l)) {
        char err[300];
        if (!c->ctx->levee_leave || c->ctx->levee_leave(c->ctx, err, sizeof err) != 0)
            throw Error(409, "refused");
    }
    return answer(c, json(c, l));
}

int backup(const puddle_call *c, puddle_jw *)
{
    Node l = one(c);
    if (!l.store)
        throw Error(409, "not_storing");
    if (!c->ctx->levee_backup)
        throw Error(409, "refused");
    c->ctx->levee_backup(c->ctx, l.id.c_str());
    return 204;
}

/* {"force": true}: forget it even though it can't be told */
int remove(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Node l = one(c);
    bool force = b.has("force") && flag(b, "force");
    if (relaying(l))
        throw Error(409, "relaying"); /* stop relaying through it first: friends have to be told where we are */
    if (call(c, l, "POST", "release", "{}").status != 200 && !force)
        throw Error(502, "unreachable");
    for (const std::string &p : listed_in(c, l.id))
        unlist(c, p, l.id);
    if (puddle_account_remove(account(c->ctx), KIND, l.id.c_str()) != 0)
        throw Error::internal();
    return 204;
}

/* {"pool": id}: list it in the Pool, as what it says it is (a seed node, so members call it; a voice server, so they can
 * talk on it), and have it hold the Pool. Asking again takes up a role or a location it has since changed to. */
int assign(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Node l = one(c);
    std::string id = b.id("pool");
    Peer &p = peer(c);
    if (!p.with(id, [](Replica &) {}))
        throw Error(404, "no_pool");
    Reply status = call(c, l, "GET", "status");
    if (status.status != 200)
        throw Error(502, "unreachable");
    std::string raw, location;
    /* a node from before voice says neither: it seeds */
    const bool seeds = !pool::json_get_raw(status.body, "seed", &raw) || raw != "false";
    const bool voice = pool::json_get_raw(status.body, "voice", &raw) && raw == "true";
    pool::json_get(status.body, "location", &location);
    if (!location.empty() && !pool::location_ok(location))
        location.clear();
    bool node = false, server = false;
    p.with(id, [&](Replica &r) {
        auto n = r.state().nodes.find(l.id);
        node = n != r.state().nodes.end() && n->second.address == l.address;
        auto v = r.state().voice.find(l.id);
        server = v != r.state().voice.end() && v->second.address == l.address && v->second.location == location;
    });
    if (((seeds && !node) || (voice && !server)) && !p.may_add_node(id))
        throw Error(409, "not_allowed"); /* founders, unless they let members */
    if (seeds && !node && !p.add_node(id, l.sign, l.seal, l.address))
        throw Error(409, "refused");
    if (voice && !server && !p.add_voice_server(id, l.sign, l.seal, l.address, location))
        throw Error(409, "refused");
    if (!seeds)
        p.remove_node(id, l.id); /* it stopped seeding */
    if (!voice)
        p.remove_voice_server(id, l.id);

    /* where it fetches from: us if we seed, else another seeder. And the admin log, so that it knows the members even if
     * it can't call us: what we have after that we push, as to any seeder. */
    std::string seeder;
    std::vector<std::string> batches(1);
    p.with(id, [&](Replica &r) {
        pool::Remote from;
        if (!r.seeder(p.self(), &from))
            for (const pool::Remote &other : r.seeders(p.self()))
                if (other.id != l.id) {
                    from = other;
                    break;
                }
        if (!from.id.empty())
            seeder = ",\"seeder\":{\"id\":\"" + from.id + "\",\"address\":" + pool::json_str(from.address) + ",\"sign\":\"" +
                     pool::b64(from.sign.data(), 32) + "\",\"seal\":\"" + pool::b64(from.seal.data(), 32) + "\"}";
        for (const pool::Event *e : r.log(id)) {
            if (batches.back().size() > EVENTS_A_REQUEST)
                batches.emplace_back();
            batches.back() += (batches.back().empty() ? "" : ",") +
                              ("{\"event\":" + e->text + ",\"sig\":" + pool::json_str(e->sig) + "}");
        }
    });
    for (const std::string &events : batches)
        if (call(c, l, "POST", "pools/add", "{\"pool\":\"" + id + "\"" + seeder + ",\"events\":[" + events + "]}").status != 200)
            throw Error(502, "unreachable"); /* asking again is harmless */
    return 204;
}

/* {"pool": id}: out of the Pool, and what it kept of it deleted */
int unassign(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Node l = one(c);
    std::string id = b.id("pool");
    bool unlisted = unlist(c, id, l.id);
    if (call(c, l, "POST", "pools/remove", "{\"pool\":\"" + id + "\"}").status != 200 && !unlisted)
        throw Error(502, "unreachable");
    return 204;
}

} // namespace

#define LEVEE "/api/v1/levees/{levee:id}"
extern "C" const puddle_route puddle_levee_node_routes[] = {
    { "GET", "/api/v1/levees", PUDDLE_AUTH_OWNER, 0, list, NULL },
    { "POST", "/api/v1/levees/add", PUDDLE_AUTH_OWNER, 2048, add, NULL },
    { "GET", LEVEE, PUDDLE_AUTH_OWNER, 0, get, NULL },
    { "POST", LEVEE "/settings", PUDDLE_AUTH_OWNER, 256, settings, NULL },
    { "POST", LEVEE "/relay", PUDDLE_AUTH_OWNER, 256, relay, NULL },
    { "POST", LEVEE "/backup", PUDDLE_AUTH_OWNER, 64, backup, NULL },
    { "POST", LEVEE "/remove", PUDDLE_AUTH_OWNER, 256, remove, NULL },
    { "POST", LEVEE "/pools/add", PUDDLE_AUTH_OWNER, 256, assign, NULL },
    { "POST", LEVEE "/pools/remove", PUDDLE_AUTH_OWNER, 256, unassign, NULL },
};
extern "C" const size_t puddle_levee_node_routes_count = sizeof puddle_levee_node_routes / sizeof puddle_levee_node_routes[0];
