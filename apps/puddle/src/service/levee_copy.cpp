#include "service/levee_copy.h"

#include "api/levees.h"
#include "base/json.h"
#include "base/log.h"
#include "core/account.h"
#include "core/devsync.h"
#include "core/identity.h"
#include "events/message.h"
#include "federation/own.h"
#include "platform/clock.h"
#include "storage/files.h"
#include "storage/storage.h"

#include <puddle_proto.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace puddle;
using levees::Node;
using pool::json_get;
using pool::json_get_int;
using pool::json_get_raw;
using pool::json_items;
using pool::json_str;

/* An object is named "<kind>.<lane>.<content>". The lane says which request it answers (a day of a chat, a group, a file's
 * chunk), the content what the answer was, both as tags under the copy's key, so the Levee learns neither. Inside, a blob
 * (the wiki's protocol/storage) under that key: a line saying which request, then the answer's bytes.
 *
 *   read whole on every catch-up:  a account day, c chat day, g group, p Pool day, l files list, q Pool files list
 *   fetched when asked for:        m picture slice, f file manifest, k file chunk, r Pool file manifest or chunk */

std::string puddle_copy_seal(const unsigned char hk[PP_HISTORY_KEY_LEN], const std::string &plain)
{
    unsigned char salt[PP_BLOB_SALT_LEN], head[PP_BLOB_HEADER_LEN], key[32];
    if (RAND_bytes(salt, sizeof salt) != 1 || pp_blob_header(salt, head) != 0 || pp_blob_key(hk, salt, key) != 0)
        return "";
    std::string out((const char *)head, sizeof head);
    for (size_t at = 0; at < plain.size(); at += PP_FRAME_MAX) {
        const size_t n = std::min<size_t>(PP_FRAME_MAX, plain.size() - at), was = out.size();
        out.resize(was + n + PP_FRAME_OVERHEAD);
        if (pp_blob_seal_frame(key, nullptr, plain.data() + at, n, (unsigned char *)&out[was]) != 0)
            return "";
    }
    OPENSSL_cleanse(key, sizeof key);
    return out;
}

bool puddle_copy_open(const unsigned char hk[PP_HISTORY_KEY_LEN], const std::string &sealed, std::string &plain)
{
    unsigned char salt[PP_BLOB_SALT_LEN], key[32];
    if (sealed.size() < PP_BLOB_HEADER_LEN || pp_blob_header_parse((const unsigned char *)sealed.data(), sealed.size(), salt) != 0 ||
        pp_blob_key(hk, salt, key) != 0)
        return false;
    std::vector<unsigned char> frame(PP_FRAME_MAX);
    plain.clear();
    for (size_t at = PP_BLOB_HEADER_LEN; at < sealed.size();) {
        size_t used = 0, n = 0;
        if (pp_blob_open_frame(key, (const unsigned char *)sealed.data() + at, sealed.size() - at, &used, frame.data(), &n) != 0)
            return false;
        plain.append((const char *)frame.data(), n);
        at += used;
    }
    return true;
}

namespace {

constexpr size_t PIECE = 384 * 1024; /* of an object, per request */
constexpr size_t MEDIA_SLICE = 512 * 1024;
constexpr int64_t SAVE_EVERY_MS = 30000; /* how often the notes are saved while much is being put */
const char *const NOTES = "levee-copies.json";

struct Worker {
    puddle_ctx *ctx = nullptr;
    std::thread thread;
    std::mutex mu;
    std::condition_variable cv;
    bool stop = false;
    std::atomic<bool> poked{ true };
};

/* What one lane holds that this device put there */
struct Entry {
    std::string name, from; /* `from`: what it was made of, to see whether it changed */
    std::string day;        /* "" for what no day bounds */
    std::string files;      /* a chat day: the files its messages carry, comma-separated */
};

struct State {
    std::string kid, rev; /* `rev`: the copy's when it was last taken from */
    std::map<std::string, Entry> put;        /* by lane */
    std::map<std::string, std::string> seen; /* names taken from the copy (or put), to their day */
};

struct Copy {
    Worker *w;
    const Node *node;
    unsigned char key[PP_HISTORY_KEY_LEN];
    State state;
    std::string since; /* the first day kept; "" for all */
    bool ok = true;
    bool dirty = false; /* the notes have changed since they were saved */
    int64_t saved = puddle_wall_ms();

    bool stopping() const
    {
        std::lock_guard<std::mutex> g(w->mu);
        return w->stop;
    }
};

std::string dash(const std::string &s) { return s.empty() ? "-" : s; }
std::string undash(const std::string &s) { return s == "-" ? "" : s; }

std::string record_name(const Node &n) { return "levee-copy-" + n.id; }

State load(puddle_ctx *ctx, const Node &n)
{
    State s;
    char *data = nullptr;
    size_t len = 0;
    if (puddle_record_get(ctx->storage, "state", record_name(n).c_str(), &data, &len) != 0)
        return s;
    std::istringstream in(std::string(data, len));
    free(data);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream f(line);
        std::string what, a, b, c, d, e;
        f >> what >> a >> b >> c >> d >> e;
        if (what == "kid")
            s.kid = a;
        else if (what == "rev")
            s.rev = a;
        else if (what == "put" && !e.empty())
            s.put[a] = { b, undash(c), undash(d), undash(e) };
        else if (what == "seen" && !b.empty())
            s.seen[a] = undash(b);
    }
    return s;
}

void save(Copy &c)
{
    std::string out = "kid " + c.state.kid + "\nrev " + dash(c.state.rev) + "\n";
    for (const auto &[lane, e] : c.state.put)
        out += "put " + lane + " " + e.name + " " + dash(e.from) + " " + dash(e.day) + " " + dash(e.files) + "\n";
    for (const auto &[name, day] : c.state.seen)
        out += "seen " + name + " " + dash(day) + "\n";
    puddle_record_put(c.w->ctx->storage, "state", record_name(*c.node).c_str(), out.data(), out.size());
    c.dirty = false;
    c.saved = puddle_wall_ms();
}

levees::Reply call(Copy &c, const char *method, const std::string &path, const std::string &body = "")
{
    return levees::call(c.w->ctx, *c.node, method, path, body);
}

std::string name_of(const Copy &c, char kind, const char *target, const std::string &body, const std::string &plain)
{
    char out[PP_COPY_NAME_LEN + 1] = "";
    pp_copy_name(c.key, kind, target, body.c_str(), plain.data(), plain.size(), out);
    return out;
}

/* the part of a name that says which request: what a lane is found and remembered by */
std::string lane_of(const Copy &c, const char *target, const std::string &body)
{
    return name_of(c, 'a', target, body, "").substr(2, 32);
}

void forget(Copy &c, const std::vector<std::string> &names)
{
    for (size_t at = 0; at < names.size(); at += 500) {
        std::string body = "{\"names\":[";
        for (size_t i = at; i < names.size() && i < at + 500; i++)
            body += (i == at ? "\"" : ",\"") + names[i] + "\"";
        c.ok = call(c, "POST", "copy/delete", body + "]}").status == 200 && c.ok;
    }
}

/* ---- putting ---- */

/* The answer `data` to (target, body), into the copy. What this device put in the same lane before is deleted: what is
 * there now holds all of it. */
bool put(Copy &c, char kind, const char *target, const std::string &body, const std::string &data, const std::string &from,
         const std::string &day, const std::string &files = "")
{
    const std::string lane = lane_of(c, target, body);
    const std::string plain = std::string("{\"target\":\"") + target + "\",\"body\":" + json_str(body) + ",\"day\":\"" + day + "\"}\n" + data;
    const std::string name = name_of(c, kind, target, body, plain);
    Entry &e = c.state.put[lane];
    if (e.name != name) {
        const std::string sealed = puddle_copy_seal(c.key, plain);
        bool sent = !sealed.empty();
        for (size_t at = 0; sent && at < sealed.size() && !c.stopping(); at += PIECE)
            sent = call(c, "POST",
                        "copy/put?name=" + name + "&at=" + std::to_string(at) + "&total=" + std::to_string(sealed.size()),
                        sealed.substr(at, PIECE))
                       .status == 200;
        if (!sent || c.stopping()) {
            if (e.name.empty())
                c.state.put.erase(lane);
            c.ok = false;
            return false;
        }
        if (!e.name.empty()) {
            forget(c, { e.name });
            c.state.seen.erase(e.name);
        }
        e.name = name;
        c.state.seen[name] = day;
        c.dirty = true;
    }
    c.dirty = c.dirty || e.from != from || e.day != day || e.files != files;
    e.from = from;
    e.day = day;
    e.files = files;
    if (c.dirty && puddle_wall_ms() - c.saved >= SAVE_EVERY_MS)
        save(c);
    return true;
}

bool changed(Copy &c, const char *target, const std::string &body, const std::string &from)
{
    auto e = c.state.put.find(lane_of(c, target, body));
    return e == c.state.put.end() || e->second.from != from;
}

bool serve(Copy &c, const char *target, const std::string &body, std::string &out)
{
    return puddle_own_serve(c.w->ctx, target, body, out) == 200;
}

/* The file ids the messages of these events carry */
void files_in(const std::string &event, std::set<std::string> &ids)
{
    puddle_message m;
    const char *why;
    if (puddle_chat_event_parse(event.data(), event.size(), &m, &why) != 0)
        return;
    puddle_file_ref *refs;
    size_t n;
    if (m.type == PUDDLE_EV_MESSAGE && m.files && puddle_file_refs_parse(m.files, strlen(m.files), &refs, &n) == 0) {
        for (size_t i = 0; i < n; i++)
            ids.insert(refs[i].id);
        free(refs);
    }
    puddle_message_free(&m);
}

/* Every page of a day, as one: {"events":[...],"next":0}. `page(next)` makes the request for the page at `next`. */
template <typename F>
bool whole_day(Copy &c, const char *target, F page, std::string &out, std::set<std::string> *files)
{
    std::string items;
    int64_t offset = 0;
    do {
        std::string reply, events;
        if (!serve(c, target, page(offset), reply) || !json_get_raw(reply, "events", &events))
            return false;
        for (const std::string &item : json_items(events)) {
            items += (items.empty() ? "" : ",") + item;
            std::string event;
            if (files && json_get_raw(item, "event", &event))
                files_in(event, *files);
        }
        int64_t next = 0;
        json_get_int(reply, "next", &next);
        offset = next > offset ? next : 0;
    } while (offset);
    out = "{\"events\":[" + items + "],\"next\":0}";
    return true;
}

std::string day_of(int64_t days_since_1970)
{
    char out[11] = "";
    puddle_history_since(1, days_since_1970 * 86400000, out);
    return out;
}

void put_days(Copy &c, const std::string &index)
{
    std::string list;
    if (json_get_raw(index, "account", &list))
        for (const std::string &item : json_items(list)) {
            std::string day, hash, whole;
            json_get(item, "day", &day);
            json_get(item, "hash", &hash);
            const std::string body = "{\"chat\":\"\",\"day\":\"" + day + "\",\"offset\":0}";
            if (c.stopping() || !changed(c, "/stream/v1/own/events", body, hash))
                continue;
            if (whole_day(c, "/stream/v1/own/events",
                          [&](int64_t at) { return "{\"chat\":\"\",\"day\":\"" + day + "\",\"offset\":" + std::to_string(at) + "}"; },
                          whole, nullptr))
                put(c, 'a', "/stream/v1/own/events", body, whole, hash, ""); /* the account log is kept whole */
        }
    if (json_get_raw(index, "chats", &list))
        for (const std::string &item : json_items(list)) {
            std::string chat, day, hash, whole;
            json_get(item, "chat", &chat);
            json_get(item, "day", &day);
            json_get(item, "hash", &hash);
            const std::string head = "{\"chat\":\"" + chat + "\",\"day\":\"" + day + "\",\"offset\":";
            if (c.stopping() || !changed(c, "/stream/v1/own/events", head + "0}", hash))
                continue;
            std::set<std::string> files;
            if (!whole_day(c, "/stream/v1/own/events", [&](int64_t at) { return head + std::to_string(at) + "}"; }, whole, &files))
                continue;
            std::string ids;
            for (const std::string &id : files)
                ids += (ids.empty() ? "" : ",") + id;
            put(c, 'c', "/stream/v1/own/events", head + "0}", whole, hash, day, ids);
        }
    if (json_get_raw(index, "groups", &list))
        for (const std::string &item : json_items(list)) {
            std::string id, hash, record;
            json_get(item, "id", &id);
            json_get(item, "hash", &hash);
            const std::string body = "{\"id\":\"" + id + "\"}";
            if (!c.stopping() && changed(c, "/stream/v1/own/group", body, hash) && serve(c, "/stream/v1/own/group", body, record))
                put(c, 'g', "/stream/v1/own/group", body, record, hash, "");
        }
    if (json_get_raw(index, "pools", &list))
        for (const std::string &item : json_items(list)) {
            std::string id, log, hash, whole;
            int64_t n = -1;
            json_get(item, "id", &id);
            json_get(item, "log", &log);
            json_get(item, "hash", &hash);
            json_get_int(item, "day", &n);
            /* a Pool's admin log is what the rest is read by: kept whatever the window */
            const std::string day = log == id ? "" : day_of(n);
            const std::string head = "{\"id\":" + json_str(id) + ",\"log\":" + json_str(log) + ",\"day\":" + std::to_string(n) + ",\"offset\":";
            if (c.stopping() || (!day.empty() && !c.since.empty() && day < c.since) ||
                !changed(c, "/stream/v1/own/pool/events", head + "0}", hash))
                continue;
            if (whole_day(c, "/stream/v1/own/pool/events", [&](int64_t at) { return head + std::to_string(at) + "}"; }, whole, nullptr))
                put(c, 'p', "/stream/v1/own/pool/events", head + "0}", whole, hash, day);
        }
}

/* the files the messages kept carry: all of them, or those of the days kept */
void put_files(Copy &c)
{
    std::map<std::string, std::string> wanted; /* file id -> the latest day that carries it */
    for (const auto &[lane, e] : c.state.put) {
        std::istringstream ids(e.files);
        std::string id;
        while (std::getline(ids, id, ','))
            wanted[id] = std::max(wanted[id], e.day);
    }
    std::string reply, files, listed;
    if (!serve(c, "/stream/v1/own/files", "{}", reply) || !json_get_raw(reply, "files", &files))
        return;
    for (const std::string &quoted : json_items(files)) {
        if (c.stopping())
            return;
        const std::string id = quoted.size() > 2 ? quoted.substr(1, quoted.size() - 2) : "";
        if (!c.since.empty() && !wanted.count(id))
            continue;
        const std::string day = wanted.count(id) ? wanted[id] : "", want = "{\"id\":\"" + id + "\"";
        const std::string manifest_lane = lane_of(c, "/stream/v1/own/file", want + "}");
        auto had = c.state.put.find(manifest_lane);
        if (had == c.state.put.end()) {
            std::string about, chunk;
            int64_t size = -1;
            if (!serve(c, "/stream/v1/own/file", want + "}", about) || !json_get_int(about, "size", &size) || size < 0)
                continue;
            bool all = true;
            const uint32_t count = puddle_file_chunk_count(size);
            for (uint32_t n = 0; all && n < count; n++) {
                const std::string body = want + ",\"chunk\":" + std::to_string(n) + "}";
                all = serve(c, "/stream/v1/own/chunk", body, chunk) &&
                      put(c, 'k', "/stream/v1/own/chunk", body, chunk, "-", day);
            }
            /* the manifest last: once it is there, so is the file */
            if (!all || !put(c, 'f', "/stream/v1/own/file", want + "}", about, "-", day))
                continue;
        } else if (had->second.day != day) { /* carried again: it stays as long as that does */
            for (auto &[lane, e] : c.state.put)
                if (e.name[0] == 'k' && e.day == had->second.day)
                    e.day = day;
            had->second.day = day;
            c.dirty = true;
        }
        listed += (listed.empty() ? "\"" : ",\"") + id + "\"";
    }
    put(c, 'l', "/stream/v1/own/files", "{}" + std::string(c.w->ctx->device_id), "{\"files\":[" + listed + "]}", "-", "");
}

void put_pictures(Copy &c)
{
    std::set<std::string> hashes;
    puddle_account_each(
        puddle_account_of(c.w->ctx->storage), "profile",
        [](void *u, const char *, const char *json, size_t len) {
            std::string media;
            if (json_get(std::string(json, len), "media", &media))
                for (size_t at = 0; at + 64 <= media.size(); at += 65)
                    ((std::set<std::string> *)u)->insert(media.substr(at, 64));
            return 0;
        },
        &hashes);
    for (const std::string &hash : hashes) {
        size_t offset = 0;
        std::string slice;
        do {
            const std::string body = "{\"hash\":\"" + hash + "\",\"offset\":" + std::to_string(offset) + "}";
            if (c.stopping() || c.state.put.count(lane_of(c, "/stream/v1/own/media", body)))
                slice.assign(MEDIA_SLICE, '\0'); /* there already: on to the next */
            else if (!serve(c, "/stream/v1/own/media", body, slice) || slice.empty() ||
                     !put(c, 'm', "/stream/v1/own/media", body, slice, "-", ""))
                break;
            offset += slice.size();
        } while (slice.size() == MEDIA_SLICE && !c.stopping());
    }
}

void put_pool_files(Copy &c)
{
    for (const auto &[pool, ignored] : [&] {
             std::map<std::string, int> ids;
             std::string index = "{" + puddle_own_pool_index(c.w->ctx) + "}", list;
             if (json_get_raw(index, "pools", &list))
                 for (const std::string &item : json_items(list)) {
                     std::string id;
                     if (json_get(item, "id", &id))
                         ids[id] = 0;
                 }
             return ids;
         }()) {
        const std::string asked = "{\"id\":" + json_str(pool) + "}";
        std::string reply, files, listed;
        if (!serve(c, "/stream/v1/own/pool/files", asked, reply) || !json_get_raw(reply, "files", &files))
            continue;
        for (const std::string &quoted : json_items(files)) {
            if (c.stopping())
                return;
            const std::string blob = quoted.size() == 66 ? quoted.substr(1, 64) : "",
                              want = "{\"id\":" + json_str(pool) + ",\"blob\":\"" + blob + "\"";
            std::string data;
            if (!c.state.put.count(lane_of(c, "/stream/v1/own/pool/file", want + "}"))) {
                bool all = true;
                size_t n = 0;
                for (; all && serve(c, "/stream/v1/own/pool/file", want + ",\"chunk\":" + std::to_string(n) + "}", data); n++)
                    all = put(c, 'r', "/stream/v1/own/pool/file", want + ",\"chunk\":" + std::to_string(n) + "}", data, "-", "");
                if (!all || !serve(c, "/stream/v1/own/pool/file", want + "}", data) ||
                    !put(c, 'r', "/stream/v1/own/pool/file", want + "}", data, "-", ""))
                    continue;
            }
            listed += (listed.empty() ? "\"" : ",\"") + blob + "\"";
        }
        /* one lane a device: its body says which Pool, the device's id keeps two devices' lists apart */
        put(c, 'q', "/stream/v1/own/pool/files", asked + c.w->ctx->device_id, "{\"files\":[" + listed + "]}", "-", "");
    }
}

/* what has fallen out of the days kept */
void prune(Copy &c)
{
    if (c.since.empty())
        return;
    std::vector<std::string> gone;
    for (auto it = c.state.put.begin(); it != c.state.put.end();)
        if (!it->second.day.empty() && it->second.day < c.since) {
            gone.push_back(it->second.name);
            c.state.seen.erase(it->second.name);
            it = c.state.put.erase(it);
        } else
            ++it;
    for (auto it = c.state.seen.begin(); it != c.state.seen.end();)
        if (!it->second.empty() && it->second < c.since) {
            gone.push_back(it->first);
            it = c.state.seen.erase(it);
        } else
            ++it;
    c.dirty = c.dirty || !gone.empty();
    forget(c, gone);
}

/* ---- taking ---- */

bool list(Copy &c, std::set<std::string> &names)
{
    std::string after;
    for (;;) {
        levees::Reply r = call(c, "GET", "copy" + (after.empty() ? std::string() : "?after=" + after));
        std::string objects, more;
        if (r.status != 200 || !json_get_raw(r.body, "objects", &objects))
            return false;
        const std::string was = after;
        for (const std::string &item : json_items(objects)) {
            std::string name;
            if (json_get(item, "name", &name) && name.size() == 67) {
                names.insert(name);
                after = name;
            }
        }
        if (!json_get_raw(r.body, "more", &more) || more != "true" || after == was)
            return true;
    }
}

/* The object `name`, opened and checked against its name: what request it answers, and the answer. */
bool fetch(Copy &c, const std::string &name, std::string &target, std::string &body, std::string &day, std::string &data)
{
    std::string sealed, plain;
    for (;;) {
        levees::Reply r = call(c, "GET", "copy/get?name=" + name + "&at=" + std::to_string(sealed.size()));
        if (r.status != 200)
            return false;
        sealed += r.body;
        if (r.body.size() < MEDIA_SLICE)
            break;
    }
    if (!puddle_copy_open(c.key, sealed, plain))
        return false;
    const size_t end = plain.find('\n');
    if (end == std::string::npos)
        return false;
    const std::string head = plain.substr(0, end);
    data = plain.substr(end + 1);
    return json_get(head, "target", &target) && json_get(head, "body", &body) && json_get(head, "day", &day) &&
           name == name_of(c, name[0], target.c_str(), body, plain); /* it is what it was put as, not another moved here */
}

/* What the copy holds that this device hasn't had, answered to the pull as another device would answer it. */
void take(Copy &c)
{
    std::set<std::string> names;
    if (!list(c, names)) {
        c.ok = false;
        return;
    }
    /* gone from there: nothing to remember */
    for (auto it = c.state.seen.begin(); it != c.state.seen.end();)
        if (names.count(it->first))
            ++it;
        else {
            it = c.state.seen.erase(it);
            c.dirty = true;
        }
    /* a device that keeps only its last days of history takes no more than that */
    char kept[11];
    puddle_history_since(c.w->ctx->config->history_days, puddle_ctx_now_ms(c.w->ctx), kept);
    const std::string from = std::max(c.since, std::string(kept));
    const auto eager = [](char kind) { return strchr("acgplq", kind) != nullptr; };
    const bool news = std::any_of(names.begin(), names.end(),
                                  [&](const std::string &n) { return eager(n[0]) && !c.state.seen.count(n); });
    if (!news)
        return;

    std::map<std::string, std::vector<std::string>> events, groups; /* by request body */
    std::set<std::string> files;
    std::map<std::string, std::set<std::string>> pool_files;
    std::string account, chats, group_list, pools;
    std::map<std::string, std::string> took; /* name -> day */
    for (const std::string &name : names) {
        const bool listing = name[0] == 'l' || name[0] == 'q';
        if (c.stopping())
            return;
        if (!eager(name[0]) || (c.state.seen.count(name) && !listing))
            continue;
        std::string target, body, day, data;
        if (!fetch(c, name, target, body, day, data)) {
            puddle_log(PUDDLE_LOG_DEBUG, "the Levee's copy: cannot read %s", name.c_str());
            continue;
        }
        took[name] = day;
        if (!from.empty() && !day.empty() && day < from)
            continue;
        if (name[0] == 'g') {
            std::string id;
            if (!json_get(body, "id", &id))
                continue;
            groups[body].push_back(data);
            group_list += (group_list.empty() ? "" : ",") + ("{\"id\":" + json_str(id) + ",\"hash\":\"\"}");
        } else if (name[0] == 'l' || name[0] == 'q') {
            std::string array, id;
            if (!json_get_raw(data, "files", &array))
                continue;
            for (const std::string &quoted : json_items(array))
                if (name[0] == 'l')
                    files.insert(quoted);
                else if (json_get(body.substr(0, body.find('}') + 1), "id", &id))
                    pool_files[id].insert(quoted);
        } else {
            std::string array;
            if (!json_get_raw(data, "events", &array))
                continue;
            std::vector<std::string> &have = events[body];
            const bool first = have.empty();
            for (const std::string &item : json_items(array))
                have.push_back(item);
            if (!first)
                continue;
            std::string chat, d, id, log;
            int64_t n = 0;
            if (name[0] == 'p' && json_get(body, "id", &id) && json_get(body, "log", &log) && json_get_int(body, "day", &n))
                pools += (pools.empty() ? "" : ",") + ("{\"id\":" + json_str(id) + ",\"log\":" + json_str(log) +
                                                       ",\"day\":" + std::to_string(n) + ",\"hash\":\"\"}");
            else if (name[0] == 'a' && json_get(body, "day", &d))
                account += (account.empty() ? "" : ",") + ("{\"day\":\"" + d + "\",\"hash\":\"\"}");
            else if (name[0] == 'c' && json_get(body, "chat", &chat) && json_get(body, "day", &d))
                chats += (chats.empty() ? "" : ",") + ("{\"chat\":\"" + chat + "\",\"day\":\"" + d + "\",\"hash\":\"\"}");
        }
    }

    bool failed = false;
    const puddle_own_ask ask = [&](const char *target, const std::string &body, std::string &out, bool) {
        const std::string t = target;
        if (t == "/stream/v1/own/index") {
            out = "{\"device\":\"\",\"history\":0,\"account\":[" + account + "],\"chats\":[" + chats + "],\"groups\":[" + group_list +
                  "],\"pools\":[" + pools + "]}";
            return true;
        }
        if (t == "/stream/v1/own/events" || t == "/stream/v1/own/pool/events") {
            auto e = events.find(body);
            if (e == events.end())
                return false;
            out = "{\"events\":[";
            for (size_t i = 0; i < e->second.size(); i++)
                out += (i ? "," : "") + e->second[i];
            out += "],\"next\":0}";
            return true;
        }
        if (t == "/stream/v1/own/group") { /* each device's version in turn: they merge */
            auto g = groups.find(body);
            if (g == groups.end() || g->second.empty())
                return false;
            out = g->second.back();
            g->second.pop_back();
            return true;
        }
        if (t == "/stream/v1/own/files" || t == "/stream/v1/own/pool/files") {
            std::string id, all;
            const std::set<std::string> *from = &files;
            if (t == "/stream/v1/own/pool/files") {
                if (!json_get(body, "id", &id))
                    return false;
                from = &pool_files[id];
            }
            for (const std::string &quoted : *from)
                all += (all.empty() ? "" : ",") + quoted;
            out = "{\"files\":[" + all + "]}";
            return true;
        }
        const std::string start = "." + lane_of(c, target, body) + ".";
        for (const char *kind : { "f", "k", "m", "r" }) {
            auto n = names.lower_bound(kind + start);
            std::string got_target, got_body, day;
            if (n != names.end() && n->compare(0, 1 + start.size(), kind + start) == 0) {
                const bool ok = fetch(c, *n, got_target, got_body, day, out);
                failed = failed || !ok;
                return ok;
            }
        }
        return false;
    };
    if (puddle_own_pull_from(c.w->ctx, ask, INT32_MAX) < 0 || failed) {
        c.ok = false;
        return;
    }
    for (const auto &[name, day] : took)
        c.state.seen[name] = day;
    c.dirty = c.dirty || !took.empty();
}

/* ---- the pass ---- */

bool copying(const Node &n) { return n.store && n.copy; }

void note(puddle_ctx *ctx, const std::string &id, bool ok)
{
    char *data = nullptr;
    size_t len = 0;
    std::map<std::string, std::string> all;
    if (puddle_record_get(ctx->storage, "state", NOTES, &data, &len) == 0) {
        const std::string text(data, len);
        for (const Node &n : levees::all(ctx)) {
            std::string one;
            if (json_get_raw(text, n.id.c_str(), &one))
                all[n.id] = one;
        }
    }
    free(data);
    all[id] = "{\"at\":" + std::to_string(puddle_wall_ms()) + ",\"ok\":" + (ok ? "true" : "false") + "}";
    std::string out;
    for (const auto &[node, one] : all)
        out += (out.empty() ? "{\"" : ",\"") + node + "\":" + one;
    out += "}";
    puddle_record_put(ctx->storage, "state", NOTES, out.data(), out.size());
}

void pass(Worker *w, const Node &node)
{
    puddle_ctx *ctx = w->ctx;
    Copy c{ w, &node, {}, load(ctx, node), "" };
    if (!copying(node)) {
        /* turned off: what is there goes (but backups turned off keep what they have, the copy too) */
        if (!node.copy && !c.state.kid.empty() && call(c, "POST", "copy/delete", "{\"all\":true}").status == 200)
            puddle_record_remove(ctx->storage, "state", record_name(node).c_str());
        return;
    }
    levees::Reply status = call(c, "GET", "status");
    std::string offers;
    if (status.status != 200 || !json_get_raw(status.body, "copy", &offers) || offers != "true")
        return; /* out of reach, or a Levee from before copies */
    if (puddle_identity_copy_key(ctx->identity, c.key) != 0)
        return;
    char kid[65];
    puddle_identity_seal_kid(ctx->identity, kid);
    if (c.state.kid != std::string(kid, 16)) { /* first time, or the keys were rolled: start again under the new one */
        std::vector<std::string> old;
        for (const auto &[lane, e] : c.state.put)
            old.push_back(e.name);
        forget(c, old);
        c.state = State();
        c.state.kid.assign(kid, 16);
    }
    char since[11];
    puddle_history_since(node.copy_days, puddle_ctx_now_ms(ctx), since);
    c.since = since;

    std::string rev;
    json_get(status.body, "copy_rev", &rev);
    if (rev.empty() || rev != c.state.rev) {
        take(c);
        if (c.ok && !c.stopping()) {
            c.state.rev = rev;
            c.dirty = true;
        }
    }
    puddle_own_publish(ctx);
    std::string index;
    if (serve(c, "/stream/v1/own/index", "{\"device\":\"\",\"history\":0,\"since\":\"" + c.since + "\"}", index)) {
        put_days(c, index);
        prune(c);
        put_pictures(c);
        put_files(c);
        put_pool_files(c);
    } else
        c.ok = false;
    if (c.dirty)
        save(c);
    OPENSSL_cleanse(c.key, sizeof c.key);
    if (!c.stopping())
        note(ctx, node.id, c.ok);
}

void run(Worker *w)
{
    const char *every = getenv("PUDDLE_COPY_MS"); /* for tests, which can't wait a minute */
    const long wait = every && atol(every) > 0 ? atol(every) : 60000, settle = std::min(wait, 3000L);
    for (;;) {
        {
            std::unique_lock<std::mutex> hold(w->mu);
            w->cv.wait_for(hold, std::chrono::milliseconds(wait), [w] { return w->stop || w->poked.load(); });
            /* let a burst of messages land first */
            w->cv.wait_for(hold, std::chrono::milliseconds(settle), [w] { return w->stop; });
            if (w->stop)
                return;
            w->poked = false;
        }
        for (const Node &n : levees::all(w->ctx)) {
            std::unique_lock<std::mutex> hold(w->mu);
            const bool stop = w->stop;
            hold.unlock();
            if (stop)
                return;
            pass(w, n);
        }
    }
}

/* cheap, since it is called for every event that arrives */
void poke(puddle_ctx *ctx)
{
    Worker *w = (Worker *)ctx->levee_copy_worker;
    if (w && !w->poked.exchange(true))
        w->cv.notify_all();
}

} // namespace

void puddle_levee_copy_start(puddle_ctx *ctx)
{
    Worker *w = new Worker;
    w->ctx = ctx;
    ctx->levee_copy_worker = w;
    ctx->levee_copy = poke;
    w->thread = std::thread(run, w);
}

void puddle_levee_copy_stop(puddle_ctx *ctx)
{
    Worker *w = (Worker *)ctx->levee_copy_worker;
    if (!w)
        return;
    {
        std::lock_guard<std::mutex> g(w->mu);
        w->stop = true;
        w->cv.notify_all();
    }
    w->thread.join();
    ctx->levee_copy = nullptr;
    ctx->levee_copy_worker = nullptr;
    delete w;
}
