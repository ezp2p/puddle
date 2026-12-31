#include "api/api.h"
#include "api/request.hpp"
#include "core/account.h"
#include "core/context.h"
#include "core/devsync.h"
#include "core/link.h"
#include "http/client.h"
#include "pool/joining.hpp"
#include "pool/peer.hpp"
#include "storage/files.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

/* The Pools the owner is in (the wiki's protocol/pools): making one, inviting and joining with a pool:// link, its channels and
 * messages, seeding, and what an Auth Puddle does. Pools are pool/peer.hpp, which holds them; nothing here waits on the network
 * but joining. */

using namespace puddle;
using namespace puddle::api;
using pool::Peer;
using pool::Replica;

static Peer &peer(const puddle_call *c)
{
    if (!c->ctx->pools)
        throw Error::notFound();
    return *(Peer *)c->ctx->pools;
}

static int answer(const puddle_call *c, const std::string &json)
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

static const char *flag(bool b)
{
    return b ? "true" : "false";
}

/* Look at the Pool in the path; 404 no_pool if we aren't in it. */
template <typename F> static void look(const puddle_call *c, F fn)
{
    if (!peer(c).with(puddle_param(c, "pool"), fn))
        throw Error(404, "no_pool");
}

static void did(bool ok)
{
    if (!ok)
        throw Error(409, "refused"); /* not ours to do, or it would change nothing */
}

static std::string summary(Peer &p, Replica &r)
{
    const std::string &self = p.self();
    const pool::State &s = r.state();
    auto me = s.members.find(self);
    bool in = me != s.members.end() && me->second.in;
    return "{\"id\":\"" + r.id() + "\",\"me\":\"" + self + "\",\"name\":" + pool::json_str(p.name(r.id(), s.name)) + ",\"member\":" + flag(in) +
           ",\"auth\":" + flag(in && me->second.auth) + ",\"founder\":" + flag(in && me->second.founder) +
           ",\"members_lagoons\":" + flag(s.members_lagoons) +
           ",\"may_add_lagoon\":" + flag(in && (me->second.founder || s.members_lagoons)) + ",\"seeding\":" + flag(in && !me->second.address.empty()) + "}";
}

static int list_pools(const puddle_call *c, puddle_jw *)
{
    Peer &p = peer(c);
    std::string out;
    for (const std::string &id : p.pools())
        p.with(id, [&](Replica &r) { out += (out.empty() ? "" : ",") + summary(p, r); });
    return answer(c, "{\"pools\":[" + out + "]}");
}

static puddle_account *account(const puddle_call *c)
{
    puddle_account *a = puddle_account_of(c->ctx->storage);
    if (!a)
        throw Error::internal();
    return a;
}

static bool has_passphrase(const puddle_call *c, const std::string &pool)
{
    struct Find {
        const std::string &pool;
        bool found = false;
    } find{ pool };
    puddle_account_each(
        account(c), "join",
        [](void *user, const char *, const char *json, size_t len) {
            Find *f = (Find *)user;
            pool::JoinRecord r;
            f->found = pool::parse_join_record(std::string(json, len), &r) && r.pool == f->pool && r.hint.empty();
            return f->found ? 1 : 0;
        },
        &find);
    return find.found;
}

static int get_pool(const puddle_call *c, puddle_jw *)
{
    std::string out;
    look(c, [&](Replica &r) {
        const pool::State &s = r.state();
        std::string channels, members, nodes;
        for (const auto &[id, name] : s.channels) {
            auto v = s.voice_channels.find(id);
            channels += (channels.empty() ? "" : ",") +
                        ("{\"id\":\"" + id + "\",\"name\":" + pool::json_str(peer(c).name(r.id(), name)) +
                         (v == s.voice_channels.end() ? "" : ",\"kind\":\"voice\",\"voice\":" + pool::json_str(v->second)) + "}");
        }
        std::string servers;
        for (const auto &[id, v] : s.voice)
            servers += (servers.empty() ? "" : ",") + ("{\"id\":\"" + id + "\",\"address\":" + pool::json_str(v.address) +
                                                       ",\"location\":" + pool::json_str(v.location) + "}");
        for (const auto &[id, m] : s.members)
            if (m.in || m.banned) /* never an address: only seeders have one, and the app has no use for it */
                members += (members.empty() ? "" : ",") +
                           ("{\"id\":\"" + id + "\",\"founder\":" + flag(m.founder) + ",\"auth\":" + flag(m.auth) + ",\"banned\":" + flag(m.banned) +
                            ",\"seeding\":" + flag(!m.address.empty()) + "}");
        for (const auto &[id, n] : s.nodes)
            nodes += (nodes.empty() ? "" : ",") + ("{\"id\":\"" + id + "\",\"address\":" + pool::json_str(n.address) + "}");
        out = summary(peer(c), r);
        out.pop_back();
        out += std::string(",\"keep_files\":") + flag(peer(c).keeps_files(r.id()));
        out += std::string(",\"passphrase\":") + flag(has_passphrase(c, r.id()));
        std::string founders;
        for (const std::string &id : s.founders)
            founders += (founders.empty() ? "\"" : ",\"") + id + "\"";
        out += ",\"founders\":[" + founders + "]";
        out += ",\"channels\":[" + channels + "],\"members\":[" + members + "],\"nodes\":[" + nodes + "],\"voice_servers\":[" + servers + "]}";
    });
    return answer(c, out);
}

/* {"name", "founders": [user ids] of those making it with the owner} */
static int create_pool(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::vector<std::string> founders;
    if (b.has("founders")) {
        puddle_span list = b.raw("founders"), item;
        size_t cur = 0;
        int rc;
        while ((rc = puddle_json_array_next(list, &cur, &item)) == 1) {
            char who[PUDDLE_USER_ID_LEN + 1];
            if (puddle_json_string(item, who, sizeof who) != 0 || !pp_id_valid(who))
                throw Error::badRequest("bad_founders");
            founders.push_back(who);
        }
        if (rc < 0)
            throw Error::badRequest("bad_founders");
    }
    std::string id = peer(c).create(b.string("name", pool::NAME_MAX_BYTES), founders);
    did(!id.empty());
    return answer(c, "{\"id\":\"" + id + "\"}");
}

/* one POST of a join by passphrase; the answer, or "" if they would not give one */
static std::string ask(const puddle_call *c, const puddle_address &at, const char *target, const std::string &body)
{
    puddle_net_opts o = {};
    o.unsigned_request = 1; /* who is asking is nobody's business until the passphrase holds */
    puddle_net_reply r = {};
    puddle_net_request(&at, "POST", target, body.data(), body.size(), c->ctx->identity, "", &o, &r);
    std::string out;
    if (r.result == PUDDLE_NET_OK && r.status == 200 && r.body)
        out.assign(r.body, r.body_len);
    bool answered = r.result == PUDDLE_NET_OK;
    puddle_net_reply_free(&r);
    if (!answered)
        throw Error(502, "unreachable");
    return out;
}

static std::string trimmed(std::string s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), z = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, z - a + 1);
}

/* The invite behind an address and a passphrase (spec/15). A wrong passphrase and a place with none look the same. */
static std::string invite_from(const puddle_call *c, const std::string &address, const std::string &passphrase)
{
    puddle_address at;
    std::string text = trimmed(address);
    if (text.rfind("pool://", 0) == 0 || text.rfind("pond://", 0) == 0)
        text.erase(0, 7);
    if (puddle_address_parse(text.c_str(), &at) != 0)
        throw Error(400, "bad_address");
    pool::JoinClient client;
    std::string start, finish, link;
    if (!client.begin(trimmed(passphrase), &start))
        throw Error::internal();
    if (!client.answer(ask(c, at, "/join/v1/start", start), &finish) ||
        !client.invite(ask(c, at, "/join/v1/finish", finish), &link))
        throw Error(409, "wrong_passphrase");
    return link;
}

/* {"address": "host[:port]", "passphrase"} -> {"link"}: the pool:// or pond:// invite behind them, to join with */
static int resolve_invite(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string link = invite_from(c, b.string("address", 600), b.string("passphrase", 600));
    if (link.rfind("pool://", 0) != 0 && link.rfind("pond://", 0) != 0)
        throw Error(409, "wrong_passphrase");
    return answer(c, "{\"link\":" + pool::json_str(link) + "}");
}

/* {"link": "pool://..."} */
static int join_pool(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string id, why;
    if (peer(c).join(b.string("link", 8192), &id, &why) != 0) {
        if (why == "bad_link")
            throw Error(400, "bad_link");
        if (why == "offline")
            throw Error(502, "unreachable");
        throw Error(409, why == "already_joined" ? "already_joined" : "invite_refused");
    }
    return answer(c, "{\"id\":\"" + id + "\"}");
}

static void drop_join_records(const puddle_call *c, const std::string &pool, bool codes)
{
    struct Find {
        std::string pool;
        bool codes;
        std::vector<std::string> ids;
    } find{ pool, codes, {} };
    puddle_account_each(
        account(c), "join",
        [](void *user, const char *key, const char *json, size_t len) {
            Find *f = (Find *)user;
            pool::JoinRecord r;
            if (pool::parse_join_record(std::string(json, len), &r) && r.pool == f->pool && !r.hint.empty() == f->codes)
                f->ids.push_back(key);
            return 0;
        },
        &find);
    for (const std::string &id : find.ids)
        puddle_account_remove(account(c), "join", id.c_str());
}

static void keep_join_record(const puddle_call *c, const std::string &id, const std::string &passphrase, pool::JoinRecord r)
{
    if (!pool::join_password(passphrase, &r.w))
        throw Error::internal();
    std::string text = pool::join_record_text(r);
    if (puddle_account_put(account(c), "join", id.c_str(), text.data(), text.size()) != 0)
        throw Error::internal();
}

/* {"passphrase": "..."} sets the Pool's passphrase ("" takes it away); {"generate": true} makes a code good once, for a week.
 * Only who could make an invite may: they seed the Pool and are an Auth Puddle. */
static int passphrase(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    pool::JoinRecord r;
    r.pool = puddle_param(c, "pool");
    look(c, [](Replica &) {});
    if (b.has("generate")) {
        did(peer(c).may_invite(r.pool));
        std::string code = pool::join_code();
        if (code.empty())
            throw Error::internal();
        r.once = true;
        r.hint = pool::join_hint(code);
        r.expires = puddle_ctx_now_ms(c->ctx) + 7LL * 24 * 3600 * 1000;
        keep_join_record(c, pool::random_hex(16), code, r);
        return answer(c, "{\"code\":\"" + code + "\"}");
    }
    std::string phrase = trimmed(b.string("passphrase", 600));
    if (phrase.empty()) {
        drop_join_records(c, r.pool, false);
        drop_join_records(c, r.pool, true);
        return 204;
    }
    did(peer(c).may_invite(r.pool));
    keep_join_record(c, r.pool, phrase, r);
    return 204;
}

/* {"expires_in": seconds, 0 never (a week if not said), "uses": how many may join with it, 0 any (if not said)} */
static int invite(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    int64_t seconds = b.optInt("expires_in").value_or(7 * 24 * 3600), uses = b.optInt("uses").value_or(0);
    if (seconds < 0 || seconds > 366LL * 24 * 3600 || uses < 0 || uses > 100000)
        throw Error::badRequest("bad_request");
    look(c, [](Replica &) {});
    std::string link = peer(c).invite(puddle_param(c, "pool"), seconds * 1000, (int)uses);
    if (link.empty())
        throw Error(409, "not_seeding"); /* only an Auth Puddle that seeds can invite */
    return answer(c, "{\"link\":" + pool::json_str(link) + "}");
}

/* {"on": true|false, "address": "host:port" (else what we advertise)} */
static int seed(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string address;
    puddle_span on = b.raw("on");
    if (on.len == 4 && !memcmp(on.p, "true", 4)) {
        address = b.optString("address", PUDDLE_ADDR_MAX - 1).value_or("");
        char mine[PUDDLE_ADDR_MAX];
        if (address.empty() && puddle_my_address(c->ctx->config, mine, sizeof mine))
            address = mine;
        puddle_address a;
        if (address.empty())
            throw Error(409, "no_address"); /* set `advertise:`, or say the address */
        if (puddle_address_parse(address.c_str(), &a) != 0)
            throw Error::badRequest("bad_address");
        address = a.address;
    } else if (on.len != 5 || memcmp(on.p, "false", 5)) {
        throw Error::badRequest("bad_request");
    }
    look(c, [](Replica &) {});
    did(peer(c).seed(puddle_param(c, "pool"), address));
    return 204;
}

static int leave(const puddle_call *c, puddle_jw *)
{
    std::string id = puddle_param(c, "pool"), self = peer(c).self();
    bool last = false;
    look(c, [&](Replica &r) {
        int founders = 0, members = 0;
        bool mine = false;
        for (const auto &[who, m] : r.state().members) {
            founders += m.founder;
            members += m.in;
            mine = mine || (who == self && m.founder);
        }
        last = mine && founders == 1 && members > 1;
    });
    if (last)
        throw Error(409, "last_founder"); /* add another first: a Pool with members in it keeps one */
    peer(c).act(id, "member.leave", "");
    peer(c).tick(); /* tell the seeders before letting go */
    peer(c).forget(id);
    puddle_own_left(c->ctx->storage, "pool", id.c_str()); /* the owner's other devices leave it too */
    return 204;
}

/* {"name", "voice"?: a voice channel, on whichever server this allows: "" any, "AU", "AU-WA" or a server's id} */
static int create_channel(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    look(c, [](Replica &) {});
    const std::string name = b.string("name", pool::NAME_MAX_BYTES);
    std::optional<std::string> voice = b.optString("voice", 64);
    did(voice ? peer(c).add_voice_channel(puddle_param(c, "pool"), name, *voice) : peer(c).add_channel(puddle_param(c, "pool"), name));
    return 204;
}

/* {"voice": choice}: another server, or kind of server, for a voice channel */
static int channel_voice(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    const std::string choice = b.optString("voice", 64).value_or("");
    look(c, [](Replica &) {});
    did(peer(c).set_channel_voice(puddle_param(c, "pool"), puddle_param(c, "channel"), choice));
    return 204;
}

static const puddle_courier &voice_courier(const puddle_call *c)
{
    if (!c->ctx->courier || !c->ctx->courier->pool_voice_join || !c->ctx->courier->pool_voice_write)
        throw Error(409, "no_calls");
    return *c->ctx->courier;
}

/* Who is in the Pool's voice rooms: {"<channel>":{"server","here":[...]}} */
static int voice_rooms(const puddle_call *c, puddle_jw *w)
{
    look(c, [](Replica &) {});
    voice_courier(c).pool_voice_write(c->ctx, puddle_param(c, "pool"), w);
    return 200;
}

/* Join one (the owner is in one voice room, or call, at a time); then /api/v1/voice says how it goes */
static int join_voice(const puddle_call *c, puddle_jw *w)
{
    look(c, [](Replica &) {});
    const char *code = "failed";
    const puddle_courier &cr = voice_courier(c);
    if (cr.pool_voice_join(c->ctx, puddle_param(c, "pool"), puddle_param(c, "channel"), &code) != 0)
        throw Error(!strcmp(code, "unreachable") ? 502 : 409, code);
    puddle_jw_object(w);
    puddle_jw_key(w, "voice");
    cr.voice_write(c->ctx, w);
    puddle_jw_end_object(w);
    return 200;
}

/* the newest 100, or the 100 before {message}. One we hold no key for (sealed before we were given it) is "locked": it has no words. */
static int messages(const puddle_call *c, puddle_jw *)
{
    std::string channel = puddle_param(c, "channel"), out;
    bool found = false;
    Peer &p = peer(c);
    look(c, [&](Replica &r) {
        found = r.state().channels.count(channel) != 0;
        std::vector<const pool::Event *> log = r.log(channel);
        std::vector<const pool::Event *> shown;
        for (const pool::Event *e : log)
            if (e->type == "message")
                shown.push_back(e);
        size_t end = shown.size();
        std::string before = puddle_param(c, "message");
        if (!before.empty()) {
            for (end = 0; end < shown.size() && shown[end]->id != before; end++) {
            }
            if (end == shown.size())
                end = 0; /* gone, or not one of this channel's */
        }
        for (size_t i = end > 100 ? end - 100 : 0; i < end; i++) {
            const pool::Event *e = shown[i];
            out += (out.empty() ? "" : ",") +
                   ("{\"id\":\"" + e->id + "\",\"sender\":\"" + e->sender + "\",\"ts\":" + std::to_string(e->ts));
            pool::Content m;
            if (!p.read(r.id(), *e, &m)) {
                out += ",\"locked\":true}";
                continue;
            }
            std::string files;
            for (const pool::FileRef &f : m.files)
                files += (files.empty() ? "" : ",") +
                         ("{\"blob\":\"" + f.blob + "\",\"name\":" + pool::json_str(f.name) + ",\"mime\":" +
                          pool::json_str(f.mime) + ",\"size\":" + std::to_string(f.size) + ",\"here\":" +
                          flag(p.have_file(r.id(), f.blob)) + "}");
            out += ",\"body\":" + pool::json_str(m.body) + (m.ref.empty() ? "" : ",\"ref\":" + pool::json_str(m.ref)) +
                   (files.empty() ? "" : ",\"files\":[" + files + "]") + "}";
        }
    });
    if (!found)
        throw Error(404, "no_channel");
    return answer(c, "{\"messages\":[" + out + "]}");
}

/* A file the owner uploaded, sealed into the Pool. */
static pool::FileRef seal_upload(const puddle_call *c, const puddle_file_ref &ref)
{
    puddle_reader *in = c->ctx->files ? puddle_files_reader(c->ctx->files, ref.id) : NULL;
    if (!in)
        throw Error(404, "no_file");
    pool::FileRef f;
    f.name = ref.name;
    f.mime = ref.mime;
    int64_t at = 0;
    bool ok = puddle_reader_size(in) <= pool::FILE_MAX - pool::FILE_MAX / 1024 && /* what sealing adds */
              peer(c).add_file(
                  puddle_param(c, "pool"), [in, &at](void *buf, size_t n) {
                      long got = (long)puddle_reader_read(in, at, buf, n);
                      at += got > 0 ? got : 0;
                      return got;
                  }, &f);
    puddle_reader_close(in);
    if (!ok)
        throw Error(409, "bad_file");
    return f;
}

static int send(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::vector<puddle_file_ref> uploads;
    if (b.has("files"))
        uploads = filesOf(b.raw("files"));
    std::string body = uploads.empty() || b.has("body") ? b.messageBody() : std::string();
    std::string ref = b.optString("ref", 64).value_or(""), id;
    look(c, [](Replica &) {});
    std::vector<pool::FileRef> files;
    for (const puddle_file_ref &u : uploads)
        files.push_back(seal_upload(c, u));
    did(peer(c).message(puddle_param(c, "pool"), puddle_param(c, "channel"), body, ref, &id, files));
    return answer(c, "{\"id\":\"" + id + "\"}");
}

/* {"message": id, "blob": id}: fetch a file and put it with our own, to be read from /api/v1/files/<file>/content.
 * {"state":"fetching"} while it is still coming: ask again. */
static int fetch_file(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string message = b.string("message", 64), blob = b.string("blob", 64), id = puddle_param(c, "pool");
    Peer &p = peer(c);
    pool::FileRef f;
    look(c, [&](Replica &r) {
        const pool::Event *e = r.event(message);
        pool::Content m;
        if (e && r.blobs().count(blob) && p.read(id, *e, &m))
            for (const pool::FileRef &x : m.files)
                if (x.blob == blob)
                    f = x;
    });
    if (f.blob.empty() || !c->ctx->files)
        throw Error(404, "no_file");
    if (!p.have_file(id, blob)) {
        p.want_file(id, blob);
        return answer(c, "{\"state\":\"fetching\"}");
    }
    char token[PUDDLE_UPLOAD_TOKEN_LEN + 1], file[PUDDLE_FILE_ID_LEN + 1];
    if (f.size <= 0 || f.size > pool::FILE_MAX || puddle_files_upload_create(c->ctx->files, f.size, token) != 0)
        throw Error::internal();
    std::string piece, plain;
    uint32_t n = 0;
    bool ok = true;
    for (size_t i = 0; ok && i * pool::CHUNK_PLAIN < (size_t)f.size; i++) {
        ok = pool::open_chunk(c->ctx->storage, id, blob, i, f.key, &piece);
        plain += piece;
        while (ok && (plain.size() >= PUDDLE_FILE_CHUNK || (i + 1) * pool::CHUNK_PLAIN >= (size_t)f.size) && !plain.empty()) {
            size_t len = std::min(plain.size(), (size_t)PUDDLE_FILE_CHUNK);
            ok = puddle_files_upload_put(c->ctx->files, token, n++, (const unsigned char *)plain.data(), len) == 0;
            plain.erase(0, len);
        }
    }
    if (!ok || puddle_files_upload_finish(c->ctx->files, token, file) != 0) {
        puddle_files_upload_cancel(c->ctx->files, token);
        throw Error(409, "bad_file");
    }
    return answer(c, "{\"state\":\"here\",\"file\":\"" + std::string(file) + "\"}");
}

/* {"on": true|false}: keep every file of this Pool, not only those opened */
static int keep_files(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    puddle_span on = b.raw("on");
    bool yes = on.len == 4 && !memcmp(on.p, "true", 4);
    if (!yes && (on.len != 5 || memcmp(on.p, "false", 5)))
        throw Error::badRequest("bad_request");
    look(c, [](Replica &) {});
    peer(c).keep_files(puddle_param(c, "pool"), yes);
    return 204;
}

static int rename_pool(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string name = b.string("name", pool::NAME_MAX_BYTES), channel = b.has("channel") ? b.id("channel") : "";
    look(c, [](Replica &) {});
    did(peer(c).rename(puddle_param(c, "pool"), channel, name));
    return 204;
}

static int delete_message(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string message = b.string("message", 64);
    look(c, [](Replica &) {});
    did(peer(c).redact(puddle_param(c, "pool"), puddle_param(c, "channel"), message));
    return 204;
}

/* what an Auth Puddle does to a member */
static int member_act(const puddle_call *c, const char *type)
{
    look(c, [](Replica &) {});
    did(peer(c).act(puddle_param(c, "pool"), type, std::string(",\"member\":\"") + puddle_param(c, "member") + "\""));
    return 204;
}
static int remove_member(const puddle_call *c, puddle_jw *) { return member_act(c, "member.remove"); }
static int ban_member(const puddle_call *c, puddle_jw *) { return member_act(c, "member.ban"); }
static int unban_member(const puddle_call *c, puddle_jw *) { return member_act(c, "member.unban"); }
static int add_auth(const puddle_call *c, puddle_jw *) { return member_act(c, "auth.add"); }
static int remove_auth(const puddle_call *c, puddle_jw *) { return member_act(c, "auth.remove"); }

static int add_founder(const puddle_call *c, puddle_jw *)
{
    look(c, [](Replica &) {});
    did(peer(c).add_founder(puddle_param(c, "pool"), puddle_param(c, "member")));
    return 204;
}

/* {"members": bool}: whether any member may add a Lagoon, or only founders */
static int allow_lagoons(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    puddle_span v = b.raw("members");
    did(peer(c).allow_lagoons(puddle_param(c, "pool"), v.len == 4 && !memcmp(v.p, "true", 4)));
    return 204;
}

/* {"key": base64, "seal": base64, "address": "host:port"}: a dedicated pool node, as it prints itself */
static int add_node(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    pool::Key sign, seal;
    puddle_address a;
    if (!pool::unb64_key(b.string("key", 64), &sign) || !pool::unb64_key(b.string("seal", 64), &seal) ||
        puddle_address_parse(b.string("address", PUDDLE_ADDR_MAX - 1).c_str(), &a) != 0)
        throw Error::badRequest("bad_request");
    look(c, [](Replica &) {});
    did(peer(c).add_node(puddle_param(c, "pool"), sign, seal, a.address));
    return answer(c, "{\"id\":\"" + pool::node_id(sign) + "\"}");
}

static int remove_node(const puddle_call *c, puddle_jw *)
{
    Body b(c);
    std::string node = b.id("node");
    look(c, [](Replica &) {});
    did(peer(c).remove_node(puddle_param(c, "pool"), node));
    return 204;
}

#define POOL "/api/v1/pools/{pool:id}"
extern "C" const puddle_route puddle_pool_api_routes[] = {
    { "POST", "/api/v1/invites/resolve", PUDDLE_AUTH_OWNER, 4096, resolve_invite, NULL },
    { "GET", "/api/v1/pools", PUDDLE_AUTH_OWNER, 0, list_pools, NULL },
    { "POST", "/api/v1/pools/create", PUDDLE_AUTH_OWNER, 1024 * 1024, create_pool, NULL },
    { "POST", "/api/v1/pools/join", PUDDLE_AUTH_OWNER, 16384, join_pool, NULL },
    { "GET", POOL, PUDDLE_AUTH_OWNER, 0, get_pool, NULL },
    { "POST", POOL "/invite", PUDDLE_AUTH_OWNER, 1024, invite, NULL },
    { "POST", POOL "/passphrase", PUDDLE_AUTH_OWNER, 4096, passphrase, NULL },
    { "POST", POOL "/seed", PUDDLE_AUTH_OWNER, 1024, seed, NULL },
    { "POST", POOL "/rename", PUDDLE_AUTH_OWNER, 4096, rename_pool, NULL },
    { "POST", POOL "/keep_files", PUDDLE_AUTH_OWNER, 1024, keep_files, NULL },
    { "POST", POOL "/files/fetch", PUDDLE_AUTH_OWNER, 1024, fetch_file, NULL },
    { "POST", POOL "/leave", PUDDLE_AUTH_OWNER, 1024, leave, NULL },
    { "POST", POOL "/channels/create", PUDDLE_AUTH_OWNER, 4096, create_channel, NULL },
    { "GET", POOL "/voice", PUDDLE_AUTH_OWNER, 0, voice_rooms, NULL },
    { "POST", POOL "/channels/{channel:id}/voice", PUDDLE_AUTH_OWNER, 1024, channel_voice, NULL },
    { "POST", POOL "/channels/{channel:id}/voice/join", PUDDLE_AUTH_OWNER, 256, join_voice, NULL },
    { "GET", POOL "/channels/{channel:id}/messages", PUDDLE_AUTH_OWNER, 0, messages, NULL },
    { "GET", POOL "/channels/{channel:id}/messages/before/{message:event}", PUDDLE_AUTH_OWNER, 0, messages, NULL },
    { "POST", POOL "/channels/{channel:id}/send", PUDDLE_AUTH_OWNER, 64 * 1024, send, NULL },
    { "POST", POOL "/channels/{channel:id}/delete_message", PUDDLE_AUTH_OWNER, 1024, delete_message, NULL },
    { "POST", POOL "/members/{member:id}/remove", PUDDLE_AUTH_OWNER, 1024, remove_member, NULL },
    { "POST", POOL "/members/{member:id}/ban", PUDDLE_AUTH_OWNER, 1024, ban_member, NULL },
    { "POST", POOL "/members/{member:id}/unban", PUDDLE_AUTH_OWNER, 1024, unban_member, NULL },
    { "POST", POOL "/members/{member:id}/add_auth", PUDDLE_AUTH_OWNER, 1024, add_auth, NULL },
    { "POST", POOL "/members/{member:id}/remove_auth", PUDDLE_AUTH_OWNER, 1024, remove_auth, NULL },
    { "POST", POOL "/members/{member:id}/add_founder", PUDDLE_AUTH_OWNER, 1024, add_founder, NULL },
    { "POST", POOL "/lagoons", PUDDLE_AUTH_OWNER, 256, allow_lagoons, NULL },
    { "POST", POOL "/nodes/add", PUDDLE_AUTH_OWNER, 1024, add_node, NULL },
    { "POST", POOL "/nodes/remove", PUDDLE_AUTH_OWNER, 1024, remove_node, NULL },
};
extern "C" const size_t puddle_pool_api_routes_count = sizeof puddle_pool_api_routes / sizeof puddle_pool_api_routes[0];
