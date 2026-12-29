#include "api/api.h"
#include "api/request.hpp"
#include "core/account.h"
#include "core/link.h"
#include "http/client.h"
#include "pool/peer.hpp"

#include <cstdlib>
#include <cstring>

/* The owner's Lagoons (the wiki's protocol/lagoon): dedicated seed nodes on servers, registered with this Puddle, told from
 * here which Pools to hold, and asked how they are doing. Which Lagoons are ours is in the account log (kind "lagoon", by
 * node id), so every device of the owner's knows them; which Pools one is in is what each Pool says (node.add).
 *
 * Unlike most owner routes these wait on the network: each calls the Lagoon it is about. */

using namespace puddle;
using namespace puddle::api;
using pool::Peer;
using pool::Replica;

namespace {

const char *const KIND = "lagoon";
constexpr size_t EVENTS_A_REQUEST = 256 * 1024; /* of a Pool's admin log, when handing it over */

struct Lagoon {
    std::string id, address;
    pool::Key sign{}, seal{};
};

struct Reply {
    int status = 0; /* 0: nobody answered, or what did could not prove it is the Lagoon */
    bool refused = false;
    std::string body;
};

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

puddle_account *account(const puddle_call *c)
{
    puddle_account *a = puddle_account_of(c->ctx->storage);
    if (!a)
        throw Error::internal();
    return a;
}

std::string record(const Lagoon &l)
{
    return "{\"address\":" + pool::json_str(l.address) + ",\"sign\":\"" + pool::b64(l.sign.data(), 32) + "\",\"seal\":\"" +
           pool::b64(l.seal.data(), 32) + "\"}";
}

bool parse(const std::string &id, const std::string &rec, Lagoon *l)
{
    std::string sign, seal;
    l->id = id;
    return pool::json_get(rec, "address", &l->address) && pool::json_get(rec, "sign", &sign) && pool::json_get(rec, "seal", &seal) &&
           pool::unb64_key(sign, &l->sign) && pool::unb64_key(seal, &l->seal);
}

std::vector<Lagoon> all(const puddle_call *c)
{
    std::vector<Lagoon> out;
    puddle_account_each(
        account(c), KIND,
        [](void *user, const char *key, const char *json, size_t len) {
            Lagoon l;
            if (parse(key, std::string(json, len), &l))
                ((std::vector<Lagoon> *)user)->push_back(l);
            return 0;
        },
        &out);
    return out;
}

Lagoon one(const puddle_call *c)
{
    std::string id = puddle_param(c, "lagoon");
    for (const Lagoon &l : all(c))
        if (l.id == id)
            return l;
    throw Error(404, "no_lagoon");
}

Reply send(const puddle_call *c, const Lagoon &l, const char *method, const std::string &path, const std::string &body)
{
    Reply out;
    puddle_address addr;
    if (puddle_address_parse(l.address.c_str(), &addr) != 0)
        return out;
    puddle_net_opts o = {};
    o.peer_pub = l.sign.data();
    o.seal_pub = l.seal.data();
    o.max_body = 1024 * 1024;
    o.total_timeout_s = 20;
    puddle_net_reply r = {};
    puddle_net_request(&addr, method, ("/lagoon/v1/" + path).c_str(), body.empty() ? NULL : body.data(), body.size(),
                       c->ctx->identity, l.id.c_str(), &o, &r);
    out.status = r.result == PUDDLE_NET_OK ? r.status : 0;
    out.refused = r.status == 404; /* what a Lagoon that doesn't know us says */
    if (out.status)
        out.body.assign(r.body ? r.body : "", r.body ? r.body_len : 0);
    puddle_net_reply_free(&r);
    return out;
}

std::string claim(const puddle_call *c, const std::string &code)
{
    size_t len = 0;
    char *chain = puddle_identity_chain(c->ctx->identity, &len);
    std::string text(chain ? chain : "", chain ? len : 0);
    free(chain);
    return "{\"chain\":" + pool::json_str(text) + ",\"code\":" + pool::json_str(code) + "}";
}

/* Call our Lagoon. One that no longer knows us has our keys from before we changed them: show it the new chain. */
Reply call(const puddle_call *c, const Lagoon &l, const char *method, const std::string &path, const std::string &body = "")
{
    Reply r = send(c, l, method, path, body);
    if (r.refused && send(c, l, "POST", "claim", claim(c, "")).status == 200)
        r = send(c, l, method, path, body);
    return r;
}

/* The Pools that list this Lagoon, as a seed node or a voice server. */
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

std::string json(const puddle_call *c, const Lagoon &l)
{
    std::string pools;
    for (const std::string &p : listed_in(c, l.id))
        pools += (pools.empty() ? "\"" : ",\"") + p + "\"";
    return "{\"id\":\"" + l.id + "\",\"address\":" + pool::json_str(l.address) + ",\"pools\":[" + pools + "]}";
}

int list(const puddle_call *c, puddle_jw *)
{
    std::string out;
    for (const Lagoon &l : all(c))
        out += (out.empty() ? "" : ",") + json(c, l);
    return answer(c, "{\"lagoons\":[" + out + "]}");
}

/* asked how it is: {..., "reachable", "status": what it says of itself} */
int get(const puddle_call *c, puddle_jw *)
{
    Lagoon l = one(c);
    Reply r = call(c, l, "GET", "status");
    std::string out = json(c, l);
    out.pop_back();
    out += r.status == 200 && puddle_json_valid_object(r.body.data(), r.body.size()) ? ",\"reachable\":true,\"status\":" + r.body + "}"
                                                                                    : ",\"reachable\":false}";
    return answer(c, out);
}

/* {"link": "lagoon://host[:port]?id=&key=&seal=&code="}; the "lagoon://" may be left off, and no port means 443 */
bool parse_link(const std::string &text, Lagoon *l, std::string *code)
{
    const std::string link = text.find("://") == std::string::npos ? "lagoon://" + text : text;
    if (link.rfind("lagoon://", 0) != 0)
        return false;
    size_t q = link.find('?');
    if (q == std::string::npos)
        return false;
    puddle_address a;
    if (puddle_address_parse(link.substr(9, q - 9).c_str(), &a) != 0)
        return false;
    l->address = a.address;
    std::string sign, seal;
    for (size_t at = q + 1; at < link.size();) {
        size_t end = link.find('&', at);
        if (end == std::string::npos)
            end = link.size();
        std::string part = link.substr(at, end - at);
        size_t eq = part.find('=');
        if (eq != std::string::npos) {
            std::string name = part.substr(0, eq), value = part.substr(eq + 1);
            if (name == "id")
                l->id = value;
            else if (name == "key")
                sign = value;
            else if (name == "seal")
                seal = value;
            else if (name == "code")
                *code = value;
        }
        at = end + 1;
    }
    return sign.size() == 52 && seal.size() == 52 && !code->empty() && pp_base32_decode(sign.c_str(), l->sign.data(), 32) == 0 &&
           pp_base32_decode(seal.c_str(), l->seal.data(), 32) == 0 && l->id == pool::node_id(l->sign);
}

int add(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Lagoon l;
    std::string code;
    if (!parse_link(b.string("link", 600), &l, &code))
        throw Error(400, "bad_link");
    Reply r = send(c, l, "POST", "claim", claim(c, code));
    if (r.status != 200)
        throw r.refused ? Error(409, "refused") : Error(502, "unreachable"); /* a code used up, or another's */
    std::string rec = record(l);
    if (puddle_account_put(account(c), KIND, l.id.c_str(), rec.data(), rec.size()) != 0)
        throw Error::internal();
    return answer(c, json(c, l));
}

/* {"force": true}: forget it even though it can't be told */
int remove(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Lagoon l = one(c);
    bool force = false;
    if (b.has("force")) {
        puddle_span f = b.raw("force");
        force = f.len == 4 && !memcmp(f.p, "true", 4);
    }
    if (call(c, l, "POST", "release", "{}").status != 200 && !force)
        throw Error(502, "unreachable");
    for (const std::string &p : listed_in(c, l.id))
        unlist(c, p, l.id);
    if (puddle_account_remove(account(c), KIND, l.id.c_str()) != 0)
        throw Error::internal();
    return 204;
}

/* {"pool": id}: list it in the Pool, as what it says it is (a seed node, so members call it; a voice server, so they can
 * talk on it), and have it hold the Pool. Asking again takes up a role or a location it has since changed to. */
int assign(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    Lagoon l = one(c);
    std::string id = b.id("pool");
    Peer &p = peer(c);
    if (!p.with(id, [](Replica &) {}))
        throw Error(404, "no_pool");
    Reply status = call(c, l, "GET", "status");
    if (status.status != 200)
        throw Error(502, "unreachable");
    std::string raw, location;
    /* a Lagoon from before voice says neither: it seeds */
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
    Lagoon l = one(c);
    std::string id = b.id("pool");
    bool unlisted = unlist(c, id, l.id);
    if (call(c, l, "POST", "pools/remove", "{\"pool\":\"" + id + "\"}").status != 200 && !unlisted)
        throw Error(502, "unreachable");
    return 204;
}

} // namespace

#define LAGOON "/api/v1/lagoons/{lagoon:id}"
extern "C" const puddle_route puddle_lagoon_routes[] = {
    { "GET", "/api/v1/lagoons", PUDDLE_AUTH_OWNER, 0, list, NULL },
    { "POST", "/api/v1/lagoons/add", PUDDLE_AUTH_OWNER, 2048, add, NULL },
    { "GET", LAGOON, PUDDLE_AUTH_OWNER, 0, get, NULL },
    { "POST", LAGOON "/remove", PUDDLE_AUTH_OWNER, 256, remove, NULL },
    { "POST", LAGOON "/pools/add", PUDDLE_AUTH_OWNER, 256, assign, NULL },
    { "POST", LAGOON "/pools/remove", PUDDLE_AUTH_OWNER, 256, unassign, NULL },
};
extern "C" const size_t puddle_lagoon_routes_count = sizeof puddle_lagoon_routes / sizeof puddle_lagoon_routes[0];
