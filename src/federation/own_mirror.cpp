#include "federation/own_mirror.h"

#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "core/account.h"
#include "core/devsync.h"
#include "core/ponds.h"
#include "core/profile.h"
#include "federation/ponds.h"
#include "pool/peer.hpp"
#include "storage/media.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include <stdlib.h>
#include <string.h>

using puddle::pool::json_get;
using puddle::pool::json_get_raw;
using puddle::pool::json_items;
using puddle::pool::json_str;
using puddle::pool::Peer;

namespace {

#define MEDIA_SLICE (512u * 1024) /* a picture is copied in slices this big */
#define POOL_PAGE_BYTES (96u * 1024)
#define YAML_MAX (512u * 1024)

std::mutex mirroring; /* one publish or apply at a time; never held while the other device is asked to do the same */

Peer *peer_of(puddle_ctx *ctx)
{
    return (Peer *)ctx->pools;
}

std::string text_of(const std::string &obj, const char *key, size_t cap = 1024)
{
    puddle_span v;
    std::vector<char> out(cap);
    if (puddle_json_member(obj.data(), obj.size(), key, &v) != 0 || puddle_json_string(v, out.data(), cap) != 0)
        return "";
    return out.data();
}

int64_t number_of(const std::string &obj, const char *key, int64_t fallback = 0)
{
    puddle_span v;
    int64_t n;
    return puddle_json_member(obj.data(), obj.size(), key, &v) == 0 && puddle_json_int64(v, &n) == 0 ? n : fallback;
}

std::string hash_of(const std::string &s)
{
    char hex[65];
    puddle_sha256_hex(s.data(), s.size(), hex);
    return hex;
}

int answer(const puddle_call *call, const std::string &data, const char *mime)
{
    call->blob->data = (unsigned char *)malloc(data.size() + 1);
    if (!call->blob->data)
        return 500;
    memcpy(call->blob->data, data.data(), data.size());
    call->blob->len = data.size();
    snprintf(call->blob->mime, sizeof call->blob->mime, "%s", mime);
    return 200;
}

std::string record_of(puddle_account *a, const char *kind, const std::string &key)
{
    char *json;
    size_t len;
    if (puddle_account_get(a, kind, key.c_str(), &json, &len) != 0)
        return "";
    std::string out(json, len);
    free(json);
    return out;
}

/* One kind of thing: what this device has, and how it takes on what the log says. */
struct Kind {
    const char *name;
    std::function<std::map<std::string, std::string>(puddle_ctx *)> here; /* key -> record */
    std::function<bool(puddle_ctx *, const std::string &, const std::string &, const puddle_own_ask *)> take;
    std::function<void(puddle_ctx *, const std::string &)> drop;
    bool leaving_wins; /* over a change made here since: a membership, yes; an edited profile, no */
};

/* ---- profiles ---- */

/* the hashes of a profile's pictures */
std::vector<std::string> pictures(const puddle_profile &p)
{
    std::vector<std::string> out;
    for (const puddle_media *m : { &p.avatar, &p.banner, &p.background })
        if (m->hash[0])
            out.push_back(m->hash);
    return out;
}

std::map<std::string, std::string> profiles_here(puddle_ctx *ctx)
{
    std::map<std::string, std::string> out;
    if (!ctx->profiles)
        return out;
    size_t room = puddle_profiles_ids(ctx->profiles, NULL, 0);
    auto ids = std::make_unique<char[][PUDDLE_PROFILE_ID_MAX + 1]>(room); /* a vector can't hold arrays everywhere */
    size_t n = std::min(room, puddle_profiles_ids(ctx->profiles, ids.get(), room));
    for (size_t i = 0; i < n; i++) {
        char *yaml;
        puddle_profile p;
        if (puddle_profiles_export(ctx->profiles, ids[i], &yaml) != 0)
            continue;
        if (puddle_profiles_get(ctx->profiles, ids[i], &p) == 0) {
            std::string media;
            for (const std::string &h : pictures(p))
                media += (media.empty() ? "" : " ") + h;
            out[ids[i]] = "{\"yaml\":" + json_str(yaml) + ",\"media\":\"" + media + "\"}";
            puddle_profile_free(&p);
        }
        free(yaml);
    }
    return out;
}

/* bring a picture from the other device, slice by slice; kept only if it is the one asked for */
bool fetch_picture(puddle_ctx *ctx, const std::string &hash, const puddle_own_ask &ask)
{
    if (puddle_media_have(ctx->storage, hash.c_str()))
        return true;
    std::string all, slice;
    do {
        std::string body = "{\"hash\":\"" + hash + "\",\"offset\":" + std::to_string(all.size()) + "}";
        if (!ask("/stream/v1/own/media", body, slice, true) || all.size() + slice.size() > PUDDLE_IMAGE_MAX_BYTES)
            return false;
        all += slice;
    } while (slice.size() == MEDIA_SLICE);
    puddle_media m;
    char err[200];
    return puddle_profiles_add_image(ctx->profiles, (const unsigned char *)all.data(), all.size(), &m, err, sizeof err) == 0 &&
           hash == m.hash;
}

bool take_profile(puddle_ctx *ctx, const std::string &id, const std::string &record, const puddle_own_ask *ask)
{
    if (!ctx->profiles || !ask)
        return false;
    std::string media = text_of(record, "media"), yaml = text_of(record, "yaml", YAML_MAX);
    for (size_t at = 0; at + 64 <= media.size(); at += 65) {
        std::string hash = media.substr(at, 64);
        if (!puddle_media_hash_valid(hash.c_str()) || !fetch_picture(ctx, hash, *ask))
            return false; /* taken without it, it would be saved without it: wait for it */
    }
    char err[400];
    if (yaml.empty() || puddle_profiles_import(ctx->profiles, id.c_str(), yaml.c_str(), err, sizeof err) != 0) {
        puddle_log(PUDDLE_LOG_WARN, "own devices: cannot take the profile %s: %s", id.c_str(), yaml.empty() ? "it is empty" : err);
        return false;
    }
    return true;
}

/* ---- Ponds ---- */

std::map<std::string, std::string> ponds_here(puddle_ctx *ctx)
{
    std::map<std::string, std::string> out;
    char(*ids)[PUDDLE_USER_ID_LEN + 1];
    size_t n;
    if (!ctx->ponds || puddle_ponds_ids(ctx->ponds, &ids, &n) != 0)
        return out;
    for (size_t i = 0; i < n; i++) {
        char *json;
        if (puddle_ponds_export(ctx->ponds, ids[i], &json) == 0) {
            out[ids[i]] = json;
            free(json);
        }
    }
    free(ids);
    return out;
}

bool take_pond(puddle_ctx *ctx, const std::string &id, const std::string &record, const puddle_own_ask *ask)
{
    return ask && puddle_pond_adopt(ctx, id.c_str(), record.data(), record.size()) == 0;
}

/* ---- Pools ---- */

std::map<std::string, std::string> pools_here(puddle_ctx *ctx)
{
    std::map<std::string, std::string> out;
    if (ctx->pools)
        for (const std::string &id : peer_of(ctx)->pools())
            out[id] = peer_of(ctx)->export_record(id);
    return out;
}

bool take_pool(puddle_ctx *ctx, const std::string &id, const std::string &record, const puddle_own_ask *ask)
{
    return ask && ctx->pools && peer_of(ctx)->adopt(id, record);
}

const std::vector<Kind> &kinds()
{
    static const std::vector<Kind> all = {
        { "profile", profiles_here, take_profile,
          [](puddle_ctx *ctx, const std::string &id) { puddle_profiles_remove(ctx->profiles, id.c_str()); }, false },
        { "pond", ponds_here, take_pond,
          [](puddle_ctx *ctx, const std::string &id) { puddle_pond_drop(ctx, id.c_str()); }, true },
        { "pool", pools_here, take_pool,
          [](puddle_ctx *ctx, const std::string &id) { peer_of(ctx)->forget(id); }, true },
    };
    return all;
}

/* One pass over a kind. With no `ask`, what is here goes into the log and nothing here changes. */
void mirror(puddle_ctx *ctx, const Kind &k, const puddle_own_ask *ask)
{
    puddle_account *a = puddle_account_of(ctx->storage);
    if (!a)
        return;
    std::map<std::string, std::string> here = k.here(ctx);
    const auto note = [&](const std::string &key, const std::string &record) {
        puddle_own_set_mirrored(ctx->storage, k.name, key.c_str(), hash_of(record).c_str());
    };
    const auto publish = [&](const std::string &key, const std::string &record) {
        if (puddle_account_put(a, k.name, key.c_str(), record.data(), record.size()) == 0)
            note(key, record);
    };
    /* the log's record as this device would write it, so the two can be compared */
    const auto same = [](const std::string &x, const std::string &y, std::initializer_list<const char *> fields) {
        for (const char *f : fields) {
            std::string p, q;
            json_get_raw(x, f, &p);
            json_get_raw(y, f, &q);
            if (p != q)
                return false;
        }
        return true;
    };
    const auto alike = [&](const std::string &x, const std::string &y) {
        if (!strcmp(k.name, "profile"))
            return same(x, y, { "yaml", "media" });
        if (!strcmp(k.name, "pond"))
            return same(x, y, { "address", "key", "seal_key", "unlock", "unlock_kid" });
        return same(x, y, { "seeders", "keys", "keep" });
    };

    for (const auto &[key, mine] : here) {
        std::string theirs = record_of(a, k.name, key);
        char last[65];
        bool noted = puddle_own_mirrored(ctx->storage, k.name, key.c_str(), last) == 0;
        bool changed = noted && hash_of(mine) != last;
        if (puddle_own_has_left(ctx->storage, k.name, key.c_str())) {
            if (noted && (k.leaving_wins || !changed)) { /* deleted or left on another device */
                if (ask) {
                    k.drop(ctx, key);
                    puddle_own_set_mirrored(ctx->storage, k.name, key.c_str(), NULL);
                }
            } else {
                puddle_own_back(ctx->storage, k.name, key.c_str()); /* joined or made again here, or edited since */
                publish(key, mine);
            }
        } else if (theirs.empty()) {
            publish(key, mine);
        } else if (alike(mine, theirs)) {
            note(key, mine);
        } else if (changed) {
            publish(key, mine);
        } else if (ask && k.take(ctx, key, theirs, ask)) { /* changed elsewhere; or first met: what the log has stands */
            note(key, theirs);
        }
    }

    std::vector<std::pair<std::string, std::string>> missing;
    struct Gather {
        const std::map<std::string, std::string> &here;
        std::vector<std::pair<std::string, std::string>> &missing;
    } g{ here, missing };
    puddle_account_each(
        a, k.name,
        [](void *u, const char *key, const char *json, size_t len) {
            Gather *g = (Gather *)u;
            if (!g->here.count(key))
                g->missing.emplace_back(key, std::string(json, len));
            return 0;
        },
        &g);
    for (const auto &[key, record] : missing)
        if (ask && !puddle_own_has_left(ctx->storage, k.name, key.c_str()) && k.take(ctx, key, record, ask))
            note(key, record);
}

/* The profile a new device was given at its first start is nobody's: if the other device's profiles don't include it, it
 * goes, rather than turn up beside them everywhere. Only one with nothing but a name, never yet shared. */
void drop_starter(puddle_ctx *ctx)
{
    std::map<std::string, std::string> here = profiles_here(ctx);
    puddle_account *a = puddle_account_of(ctx->storage);
    char *yaml;
    puddle_profile p;
    char last[65];
    if (here.size() != 1 || here.begin()->first != "default" || !a || !record_of(a, "profile", "default").empty() ||
        puddle_own_mirrored(ctx->storage, "profile", "default", last) == 0)
        return;
    bool others = false;
    puddle_account_each(
        a, "profile",
        [](void *u, const char *, const char *, size_t) {
            *(bool *)u = true;
            return 1;
        },
        &others);
    if (!others || puddle_profiles_get(ctx->profiles, "default", &p) != 0)
        return;
    bool bare = !p.blurb && !p.about && !p.pronouns && !p.nlinks && p.color.kind != PUDDLE_COLOR_SOLID &&
                p.color.kind != PUDDLE_COLOR_GRADIENT && pictures(p).empty();
    puddle_profile_free(&p);
    if (bare && puddle_profiles_export(ctx->profiles, "default", &yaml) == 0) {
        free(yaml);
        puddle_profiles_remove(ctx->profiles, "default");
    }
}

/* ---- serving the other device ---- */

bool body_of(const puddle_call *call, std::string &out)
{
    out.assign((const char *)call->body, call->body_len);
    return puddle_json_valid_object(out.data(), out.size());
}

int media_post(const puddle_call *call, puddle_jw *w)
{
    std::string body;
    if (!body_of(call, body))
        return puddle_fail(w, 400, "bad_request");
    std::string hash = text_of(body, "hash");
    int64_t offset = number_of(body, "offset");
    unsigned char *data = NULL;
    size_t len = 0;
    char mime[40];
    if (!puddle_media_hash_valid(hash.c_str()) || offset < 0 ||
        puddle_media_read(call->ctx->storage, hash.c_str(), PUDDLE_IMAGE_MAX_BYTES, &data, &len, mime) != 0)
        return puddle_fail(w, 404, "not_found");
    std::string slice;
    if ((size_t)offset < len)
        slice.assign((const char *)data + offset, std::min((size_t)MEDIA_SLICE, len - (size_t)offset));
    free(data);
    return answer(call, slice, "application/octet-stream");
}

int pool_events_post(const puddle_call *call, puddle_jw *w)
{
    std::string body, items;
    if (!body_of(call, body) || !call->ctx->pools)
        return puddle_fail(w, 400, "bad_request");
    std::string id = text_of(body, "id"), log = text_of(body, "log");
    int64_t day = number_of(body, "day", -1), offset = number_of(body, "offset");
    size_t next = 0;
    if (offset < 0 || !peer_of(call->ctx)->with(id, [&](puddle::pool::Replica &r) {
            std::vector<const puddle::pool::Event *> all = r.day(log, day);
            size_t i = (size_t)offset;
            for (; i < all.size() && items.size() < POOL_PAGE_BYTES; i++)
                items += (items.empty() ? "{\"event\":" : ",{\"event\":") + all[i]->text + ",\"sig\":" + json_str(all[i]->sig) + "}";
            next = i < all.size() ? i : 0;
        }))
        return puddle_fail(w, 404, "not_found");
    return answer(call, "{\"events\":[" + items + "],\"next\":" + std::to_string(next) + "}", "application/json");
}

/* the files of a Pool that are here whole */
int pool_files_post(const puddle_call *call, puddle_jw *w)
{
    std::string body, out;
    if (!body_of(call, body) || !call->ctx->pools)
        return puddle_fail(w, 400, "bad_request");
    std::string id = text_of(body, "id");
    if (!peer_of(call->ctx)->with(id, [&](puddle::pool::Replica &r) {
            for (const auto &[blob, ref] : r.blobs())
                if (puddle::pool::whole_file(call->ctx->storage, id, blob))
                    out += (out.empty() ? "\"" : ",\"") + blob + "\"";
        }))
        return puddle_fail(w, 404, "not_found");
    return answer(call, "{\"files\":[" + out + "]}", "application/json");
}

/* a file's manifest ({"id","blob"}), or one chunk of it ({"id","blob","chunk"}) */
int pool_file_post(const puddle_call *call, puddle_jw *w)
{
    std::string body, data;
    if (!body_of(call, body) || !call->ctx->pools)
        return puddle_fail(w, 400, "bad_request");
    std::string id = text_of(body, "id"), blob = text_of(body, "blob");
    int64_t n = number_of(body, "chunk", -1);
    bool known = false;
    peer_of(call->ctx)->with(id, [&](puddle::pool::Replica &r) { known = r.blobs().count(blob) != 0; });
    if (!known || n > 1000000 ||
        !(n < 0 ? puddle::pool::get_manifest(call->ctx->storage, id, blob, &data)
                : puddle::pool::get_chunk(call->ctx->storage, id, blob, (size_t)n, &data)))
        return puddle_fail(w, 404, "not_found");
    return answer(call, data, "application/octet-stream");
}

} // namespace

void puddle_own_publish(puddle_ctx *ctx)
{
    if (!ctx->storage)
        return;
    std::lock_guard<std::mutex> hold(mirroring);
    if (ctx->profiles)
        drop_starter(ctx);
    for (const Kind &k : kinds())
        mirror(ctx, k, NULL);
}

void puddle_own_apply(puddle_ctx *ctx, const puddle_own_ask &ask)
{
    if (!ctx->storage)
        return;
    std::lock_guard<std::mutex> hold(mirroring);
    if (ctx->profiles)
        drop_starter(ctx);
    for (const Kind &k : kinds())
        mirror(ctx, k, &ask);
}

std::string puddle_own_pool_index(puddle_ctx *ctx)
{
    std::string out;
    if (ctx->pools)
        for (const std::string &id : peer_of(ctx)->pools())
            peer_of(ctx)->with(id, [&](puddle::pool::Replica &r) {
                for (const std::string &log : r.logs()) /* the admin log first: it is needed to take the others */
                    for (const puddle::pool::Day &d : r.days(log))
                        out += std::string(out.empty() ? "" : ",") + "{\"id\":\"" + id + "\",\"log\":\"" + log +
                               "\",\"day\":" + std::to_string(d.day) + ",\"hash\":\"" + d.hash + "\"}";
            });
    return "\"pools\":[" + out + "]";
}

void puddle_own_pull_pools(puddle_ctx *ctx, const std::string &index, const puddle_own_ask &ask, int chunks)
{
    std::string list;
    if (!ctx->pools || !json_get_raw(index, "pools", &list))
        return;
    Peer *peer = peer_of(ctx);
    std::set<std::string> ids;
    for (const std::string &item : json_items(list)) {
        std::string id = text_of(item, "id"), log = text_of(item, "log"), hash = text_of(item, "hash"), mine;
        int64_t day = number_of(item, "day", -1), offset = 0;
        bool held = peer->with(id, [&](puddle::pool::Replica &r) {
            for (const puddle::pool::Day &d : r.days(log))
                if (d.day == day)
                    mine = d.hash;
        });
        if (!held)
            continue;
        ids.insert(id);
        if (mine == hash)
            continue;
        do {
            std::string reply, events;
            std::string body = "{\"id\":" + json_str(id) + ",\"log\":" + json_str(log) + ",\"day\":" + std::to_string(day) +
                               ",\"offset\":" + std::to_string(offset) + "}";
            if (!ask("/stream/v1/own/pool/events", body, reply, false) || !json_get_raw(reply, "events", &events))
                break;
            peer->copied(id, json_items(events));
            int64_t next = number_of(reply, "next");
            offset = next > offset ? next : 0;
        } while (offset);
    }
    for (const std::string &id : ids) {
        std::string reply, files;
        if (!ask("/stream/v1/own/pool/files", "{\"id\":" + json_str(id) + "}", reply, false) || !json_get_raw(reply, "files", &files))
            continue;
        for (const std::string &quoted : json_items(files)) {
            if (chunks <= 0)
                return;
            std::string blob = quoted.size() == 66 ? quoted.substr(1, 64) : "";
            int64_t size = -1;
            peer->with(id, [&](puddle::pool::Replica &r) {
                auto ref = r.blobs().find(blob);
                if (ref != r.blobs().end())
                    size = ref->second.size;
            });
            if (size < 0 || puddle::pool::whole_file(ctx->storage, id, blob))
                continue;
            std::string want = "{\"id\":" + json_str(id) + ",\"blob\":\"" + blob + "\"", data;
            std::vector<size_t> missing;
            if (!puddle::pool::missing_chunks(ctx->storage, id, blob, &missing) &&
                (!ask("/stream/v1/own/pool/file", want + "}", data, true) ||
                 !puddle::pool::put_manifest(ctx->storage, id, blob, size, data) ||
                 !puddle::pool::missing_chunks(ctx->storage, id, blob, &missing)))
                continue;
            for (size_t n : missing) {
                if (chunks <= 0)
                    return;
                chunks--;
                if (!ask("/stream/v1/own/pool/file", want + ",\"chunk\":" + std::to_string(n) + "}", data, true) ||
                    !puddle::pool::put_chunk(ctx->storage, id, blob, n, data))
                    break;
            }
        }
    }
}

const puddle_route puddle_own_mirror_routes[] = {
    { "POST", "/stream/v1/own/media",       PUDDLE_AUTH_SELF, 4096, media_post, NULL },
    { "POST", "/stream/v1/own/pool/events", PUDDLE_AUTH_SELF, 4096, pool_events_post, NULL },
    { "POST", "/stream/v1/own/pool/files",  PUDDLE_AUTH_SELF, 4096, pool_files_post, NULL },
    { "POST", "/stream/v1/own/pool/file",   PUDDLE_AUTH_SELF, 4096, pool_file_post, NULL },
};
const size_t puddle_own_mirror_routes_count = sizeof puddle_own_mirror_routes / sizeof puddle_own_mirror_routes[0];
