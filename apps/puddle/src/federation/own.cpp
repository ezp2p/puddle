#include "federation/own.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "core/account.h"
#include "core/devices.h"
#include "core/devsync.h"
#include "core/levee.h"
#include "core/link.h"
#include "events/message.h"
#include "federation/files.h"
#include "federation/own_mirror.h"
#include "storage/files.h"
#include "http/client.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KIND "puddle"                  /* the owner's devices, in the account log */
#define PAGE_BYTES (96u * 1024)        /* a page of events stops growing past this */
#define PAGE_EVENTS 200
#define ANSWER_MAX (8u * 1024 * 1024)  /* the largest index or page taken */
#define PULL_CHUNKS 64                 /* file chunks (MiB) fetched per pull; the next pull carries on */
#define FILES_MAX 100000               /* file ids listed to another device */

namespace {

std::string str_member(const char *json, size_t len, const char *key, size_t cap = 512)
{
    puddle_span v;
    std::vector<char> out(cap);
    if (puddle_json_member(json, len, key, &v) != 0 || puddle_json_string(v, out.data(), cap) != 0)
        return "";
    return out.data();
}

int64_t int_member(const char *json, size_t len, const char *key, int64_t fallback = 0)
{
    puddle_span v;
    int64_t n;
    return puddle_json_member(json, len, key, &v) == 0 && puddle_json_int64(v, &n) == 0 ? n : fallback;
}

bool day_ok(const std::string &d)
{
    return d.size() == 10 && d.find_first_not_of("0123456789-") == std::string::npos;
}

std::string quoted(const std::string &s)
{
    std::vector<char> buf(s.size() * 6 + 3);
    puddle_jw w;
    puddle_jw_init(&w, buf.data(), buf.size());
    puddle_jw_string(&w, s.c_str());
    size_t n = puddle_jw_finish(&w);
    return std::string(buf.data(), n);
}

/* one hash for a set of events, whatever order they are kept in */
std::string set_hash(std::vector<std::string> &ids)
{
    std::sort(ids.begin(), ids.end());
    std::string all;
    for (const std::string &id : ids)
        all += id + "\n";
    char hex[65];
    puddle_sha256_hex(all.data(), all.size(), hex);
    return hex;
}

struct Day {
    std::string day;
    size_t count;
    std::string hash;
};

std::vector<Day> account_days(puddle_account *a)
{
    std::vector<Day> out;
    puddle_account_days(
        a,
        [](void *u, const char *day, size_t count) {
            ((std::vector<Day> *)u)->push_back({ day, count, "" });
            return 0;
        },
        &out);
    for (Day &d : out) {
        std::vector<std::string> ids;
        puddle_account_day(
            a, d.day.c_str(), 0,
            [](void *u, const char *event, size_t len, const char *) {
                char hex[65];
                puddle_sha256_hex(event, len, hex);
                ((std::vector<std::string> *)u)->push_back(hex);
                return 0;
            },
            &ids);
        d.hash = set_hash(ids);
    }
    return out;
}

/* the chats this device copies: a DM with everyone there is a stream record for */
std::vector<std::string> dm_chats(puddle_ctx *ctx)
{
    std::vector<std::string> out;
    char me[PUDDLE_USER_ID_LEN + 1], chat[PUDDLE_USER_ID_LEN + 1];
    puddle_identity_id(ctx->identity, me);
    puddle_stream *list = NULL;
    size_t n = 0;
    if (puddle_streams_list(ctx->streams, &list, &n) != 0)
        return out;
    for (size_t i = 0; i < n; i++)
        if (!list[i].provisional && puddle_dm_chat_id(me, list[i].id, chat) == 0)
            out.push_back(chat);
    for (size_t i = 0; i < n; i++)
        puddle_stream_free(&list[i]);
    free(list);
    return out;
}

/* the groups we have a record of */
std::vector<std::string> group_ids(puddle_ctx *ctx)
{
    std::vector<std::string> out;
    puddle_group *list = NULL;
    size_t n = 0;
    if (ctx->groups && puddle_groups_list(ctx->groups, &list, &n) == 0) {
        for (size_t i = 0; i < n; i++)
            out.push_back(list[i].id);
        puddle_group_list_free(list, n);
    }
    return out;
}

/* a group's record as we hold it, "" if we have none; its hash in `hash` */
std::string group_record(puddle_ctx *ctx, const std::string &id, std::string &hash)
{
    puddle_group g;
    std::string out;
    if (!ctx->groups || puddle_groups_get(ctx->groups, id.c_str(), &g) != 0)
        return out;
    size_t len = 0;
    char *json = puddle_group_encode(&g, &len);
    if (json) {
        out.assign(json, len);
        char hex[65];
        puddle_sha256_hex(json, len, hex);
        hash = hex;
        free(json);
    }
    puddle_group_free(&g);
    return out;
}

/* what the account log says of the owner's other devices: their history, by device id */
std::vector<std::pair<std::string, int>> devices(const puddle_ctx *ctx)
{
    struct Gather {
        const char *mine;
        std::vector<std::pair<std::string, int>> found;
    } g = { ctx->device_id, {} };
    puddle_account_each(
        puddle_account_of(ctx->storage), KIND,
        [](void *u, const char *key, const char *json, size_t len) {
            Gather *g = (Gather *)u;
            if (strcmp(key, g->mine) != 0)
                g->found.emplace_back(key, (int)int_member(json, len, "history"));
            return 0;
        },
        &g);
    return g.found;
}

void remember(puddle_ctx *ctx, const std::string &id, int history)
{
    if (id.size() != 16 || id.find_first_not_of("0123456789abcdef") != std::string::npos || id == ctx->device_id)
        return;
    std::string json = "{\"history\":" + std::to_string(history) + "}";
    puddle_account_put(puddle_account_of(ctx->storage), KIND, id.c_str(), json.data(), json.size());
}

int answer(const puddle_call *call, const std::string &json)
{
    call->blob->data = (unsigned char *)malloc(json.size() + 1);
    if (!call->blob->data)
        return 500;
    memcpy(call->blob->data, json.data(), json.size());
    call->blob->len = json.size();
    snprintf(call->blob->mime, sizeof call->blob->mime, "application/json");
    return 200;
}

int index_post(const puddle_call *call, puddle_jw *w)
{
    puddle_ctx *ctx = call->ctx;
    const char *body = (const char *)call->body;
    if (!puddle_json_valid_object(body, call->body_len) || !ctx->storage || !ctx->store)
        return puddle_fail(w, 400, "bad_request");
    std::string device = str_member(body, call->body_len, "device"), since = str_member(body, call->body_len, "since");
    remember(ctx, device, (int)int_member(body, call->body_len, "history"));
    puddle_own_publish(ctx); /* profiles, Ponds and Pools, as records in the account log */

    std::string out = "{\"device\":" + quoted(ctx->device_id) + ",\"history\":" + std::to_string(ctx->config->history_days);
    puddle_levee_state lv;
    if (puddle_levee_current(&lv)) { /* for a device that is being linked: the Levee is this person's, not this device's */
        char key[65], seal[65];
        puddle_hex_encode(lv.key, 32, key);
        puddle_hex_encode(lv.seal_key, 32, seal);
        out += ",\"levee\":{\"address\":" + quoted(lv.address.address) + ",\"id\":" + quoted(lv.id) + ",\"key\":\"" + key + "\",\"seal\":\"" +
               seal + "\",\"turn_port\":" + std::to_string(lv.turn_port) + ",\"turn_user\":" + quoted(lv.turn_user) +
               ",\"turn_pass\":" + quoted(lv.turn_pass) + "}";
    }
    out += ",\"account\":[";
    bool first = true;
    for (const Day &d : account_days(puddle_account_of(ctx->storage))) {
        out += std::string(first ? "" : ",") + "{\"day\":\"" + d.day + "\",\"hash\":\"" + d.hash + "\"}";
        first = false;
    }
    out += "],\"chats\":[";
    first = true;
    std::vector<std::string> chats = dm_chats(ctx), groups = group_ids(ctx);
    chats.insert(chats.end(), groups.begin(), groups.end());
    for (const std::string &chat : chats) {
        puddle_chunk_list chunks;
        char err[200];
        if (puddle_store_chunks(ctx->store, chat.c_str(), &chunks, err, sizeof err) != 0)
            continue;
        for (size_t i = 0; i < chunks.count; i++) {
            if (!since.empty() && since > chunks.items[i].day)
                continue;
            out += std::string(first ? "" : ",") + "{\"chat\":\"" + chat + "\",\"day\":\"" + chunks.items[i].day + "\",\"hash\":\"" +
                   chunks.items[i].hash + "\"}";
            first = false;
        }
        puddle_chunk_list_free(&chunks);
    }
    out += "],\"groups\":[";
    first = true;
    for (const std::string &id : groups) {
        std::string hash;
        if (group_record(ctx, id, hash).empty())
            continue;
        out += std::string(first ? "" : ",") + "{\"id\":\"" + id + "\",\"hash\":\"" + hash + "\"}";
        first = false;
    }
    out += "]," + puddle_own_pool_index(ctx) + "}";
    return answer(call, out);
}

int group_post(const puddle_call *call, puddle_jw *w)
{
    const char *body = (const char *)call->body;
    if (!puddle_json_valid_object(body, call->body_len))
        return puddle_fail(w, 400, "bad_request");
    std::string id = str_member(body, call->body_len, "id"), hash;
    std::string record = puddle_id_valid(id.c_str()) ? group_record(call->ctx, id, hash) : "";
    if (record.empty())
        return puddle_fail(w, 404, "not_found");
    return answer(call, record);
}

/* every file here whole that a message carries */
int files_post(const puddle_call *call, puddle_jw *w)
{
    (void)w;
    struct Gather {
        puddle_files *files;
        std::string out;
        size_t n;
    } g = { call->ctx->files, "", 0 };
    if (g.files)
        puddle_files_each(
            g.files,
            [](void *u, const char *id, puddle_file_state state) {
                Gather *g = (Gather *)u;
                if (state == PUDDLE_FILE_WHOLE && puddle_files_ref_count(g->files, id) > 0)
                    g->out += std::string(g->n++ ? "," : "") + "\"" + id + "\"";
                return g->n >= FILES_MAX ? 1 : 0;
            },
            &g);
    return answer(call, "{\"files\":[" + g.out + "]}");
}

/* a file's size and chunk hashes */
int file_post(const puddle_call *call, puddle_jw *w)
{
    puddle_files *files = call->ctx->files;
    const char *body = (const char *)call->body;
    if (!puddle_json_valid_object(body, call->body_len))
        return puddle_fail(w, 400, "bad_request");
    std::string id = str_member(body, call->body_len, "id");
    int64_t size = 0;
    unsigned char *hashes = NULL;
    uint32_t count = 0;
    if (!files || !puddle_file_id_valid(id.c_str()) || puddle_files_chunk_list(files, id.c_str(), &size, &hashes, &count) != 0)
        return puddle_fail(w, 404, "not_found");
    std::string hex(count * 64 + 1, '\0');
    for (uint32_t i = 0; i < count; i++)
        puddle_hex_encode(hashes + 32 * i, 32, &hex[64 * i]);
    hex.resize(count * 64);
    free(hashes);
    return answer(call, "{\"size\":" + std::to_string(size) + ",\"hashes\":\"" + hex + "\"}");
}

int chunk_post(const puddle_call *call, puddle_jw *w)
{
    puddle_files *files = call->ctx->files;
    const char *body = (const char *)call->body;
    if (!puddle_json_valid_object(body, call->body_len))
        return puddle_fail(w, 400, "bad_request");
    std::string id = str_member(body, call->body_len, "id");
    int64_t n = int_member(body, call->body_len, "chunk", -1);
    unsigned char *data = NULL;
    size_t len = 0;
    if (!files || !puddle_file_id_valid(id.c_str()) || n < 0 || n > UINT32_MAX ||
        puddle_files_read_chunk(files, id.c_str(), (uint32_t)n, &data, &len) != 0)
        return puddle_fail(w, 404, "not_found");
    call->blob->data = data;
    call->blob->len = len;
    snprintf(call->blob->mime, sizeof call->blob->mime, "application/octet-stream");
    return 200;
}

/* one event of a page: its signature, and its exact bytes as they are */
std::string page_item(const char *event, size_t len, const char *sig)
{
    return "{\"sig\":" + quoted(sig ? sig : "") + ",\"event\":" + std::string(event, len) + "}";
}

int events_post(const puddle_call *call, puddle_jw *w)
{
    puddle_ctx *ctx = call->ctx;
    const char *body = (const char *)call->body;
    if (!puddle_json_valid_object(body, call->body_len) || !ctx->storage || !ctx->store)
        return puddle_fail(w, 400, "bad_request");
    std::string chat = str_member(body, call->body_len, "chat"), day = str_member(body, call->body_len, "day");
    int64_t offset = int_member(body, call->body_len, "offset");
    if (!day_ok(day) || offset < 0 || offset > 10000000)
        return puddle_fail(w, 400, "bad_request");

    struct Page {
        std::string items;
        size_t n = 0;
        bool more = false;
        bool add(const char *event, size_t len, const char *sig)
        {
            if (n >= PAGE_EVENTS || items.size() >= PAGE_BYTES) {
                more = true;
                return false;
            }
            items += (n++ ? "," : "") + page_item(event, len, sig);
            return true;
        }
    } page;
    if (chat.empty()) {
        puddle_account_day(
            puddle_account_of(ctx->storage), day.c_str(), (size_t)offset,
            [](void *u, const char *event, size_t len, const char *sig) { return ((Page *)u)->add(event, len, sig) ? 0 : 1; }, &page);
    } else {
        puddle_event_list list;
        size_t total = 0;
        char err[200];
        if (puddle_store_day(ctx->store, chat.c_str(), day.c_str(), (size_t)offset, PAGE_EVENTS, &list, &total, err, sizeof err) != 0)
            return puddle_fail(w, 400, "bad_request");
        for (size_t i = 0; i < list.count; i++)
            if (!page.add(list.items[i].event, list.items[i].event_len, list.items[i].sig))
                break;
        page.more = (size_t)offset + page.n < total;
        puddle_event_list_free(&list);
    }
    return answer(call, "{\"events\":[" + page.items + "],\"next\":" + std::to_string(page.more ? offset + (int64_t)page.n : 0) + "}");
}

/* A request to another device of ours, at `addr`: signed by the identity we share, for it, and sealed to it. */
bool ask(puddle_ctx *ctx, const puddle_address &addr, const char *target, const std::string &body, std::string &out, std::string &err,
         bool binary = false)
{
    char me[PUDDLE_USER_ID_LEN + 1];
    unsigned char sign[32], enc[32];
    puddle_identity_id(ctx->identity, me);
    puddle_identity_public(ctx->identity, sign, enc, NULL);
    std::string extra = "X-Puddle-Device: " + std::string(ctx->device_id) + "\r\n";
    puddle_net_opts o;
    memset(&o, 0, sizeof o);
    o.peer_pub = sign;
    o.seal_pub = enc;
    o.direct = 1; /* to our own Levee, or to the device itself: never sent out through the Levee */
    o.extra_headers = extra.c_str();
    o.max_body = ANSWER_MAX;
    puddle_net_reply r;
    puddle_net_request(&addr, "POST", target, body.data(), body.size(), ctx->identity, me, &o, &r);
    bool ok = r.result == PUDDLE_NET_OK && r.status == 200 && r.body && (binary || puddle_json_valid_object(r.body, r.body_len));
    if (ok)
        out.assign(r.body, r.body_len);
    else
        err = r.result != PUDDLE_NET_OK ? r.reason : "it answered " + std::to_string(r.status);
    puddle_net_reply_free(&r);
    return ok;
}

std::string index_request(puddle_ctx *ctx)
{
    char since[11];
    puddle_history_since(ctx->config->history_days, puddle_ctx_now_ms(ctx), since);
    return "{\"device\":\"" + std::string(ctx->device_id) + "\",\"history\":" + std::to_string(ctx->config->history_days) + ",\"since\":\"" +
           since + "\"}";
}

/* every page of one day, handed to `take(event, sig)` */
template <typename F>
bool fetch_day(const puddle_own_ask &other, const std::string &chat, const std::string &day, F take)
{
    int64_t offset = 0;
    do {
        std::string reply;
        std::string body = "{\"chat\":\"" + chat + "\",\"day\":\"" + day + "\",\"offset\":" + std::to_string(offset) + "}";
        if (!other("/stream/v1/own/events", body, reply, false))
            return false;
        puddle_span events, item, ev;
        size_t cur = 0;
        if (puddle_json_member(reply.data(), reply.size(), "events", &events) != 0)
            return false;
        while (puddle_json_array_next(events, &cur, &item) == 1)
            if (puddle_json_member(item.p, item.len, "event", &ev) == 0)
                take(std::string(ev.p, ev.len), str_member(item.p, item.len, "sig", 2048));
        int64_t next = int_member(reply.data(), reply.size(), "next");
        if (next && next <= offset)
            return false;
        offset = next;
    } while (offset);
    return true;
}

/* the groups we lack, or hold differently from them */
void pull_groups(puddle_ctx *ctx, const puddle_own_ask &other, const std::string &index)
{
    puddle_span list, item;
    size_t cur = 0;
    char me[PUDDLE_USER_ID_LEN + 1];
    puddle_identity_id(ctx->identity, me);
    if (!ctx->groups || puddle_json_member(index.data(), index.size(), "groups", &list) != 0)
        return;
    while (puddle_json_array_next(list, &cur, &item) == 1) {
        std::string id = str_member(item.p, item.len, "id"), hash = str_member(item.p, item.len, "hash"), mine, record;
        if (!puddle_id_valid(id.c_str()) || (!group_record(ctx, id, mine).empty() && mine == hash) ||
            !other("/stream/v1/own/group", "{\"id\":\"" + id + "\"}", record, false))
            continue;
        struct Merge {
            puddle_group theirs;
            const char *me;
        } m = {};
        m.me = me;
        if (puddle_group_decode(record.data(), record.size(), id.c_str(), &m.theirs) != 0)
            continue;
        char why[200];
        puddle_groups_update(
            ctx->groups, id.c_str(),
            [](void *u, puddle_group *g, int exists) {
                Merge *m = (Merge *)u;
                if (!exists) {
                    *g = m->theirs;
                    memset(&m->theirs, 0, sizeof m->theirs);
                    return 0;
                }
                int r = puddle_group_merge(g, &m->theirs, m->me);
                return r > 0 ? 0 : r == 0 ? 1 : -1;
            },
            &m, why, sizeof why);
        puddle_group_free(&m.theirs);
    }
}

/* the files our messages carry that they have and we don't, a bounded number of chunks at a time */
int pull_files(puddle_ctx *ctx, const puddle_own_ask &other, int budget)
{
    std::string reply;
    puddle_span list, item;
    size_t cur = 0;
    if (!ctx->files || !other("/stream/v1/own/files", "{}", reply, false) ||
        puddle_json_member(reply.data(), reply.size(), "files", &list) != 0)
        return budget;
    while (budget > 0 && puddle_json_array_next(list, &cur, &item) == 1) {
        char id[PUDDLE_FILE_ID_LEN + 1];
        int64_t size = 0;
        if (puddle_json_string(item, id, sizeof id) != 0 || !puddle_file_id_valid(id) || puddle_files_ref_count(ctx->files, id) <= 0 ||
            puddle_files_state(ctx->files, id, &size, NULL) == PUDDLE_FILE_WHOLE)
            continue;
        std::string about, want = "{\"id\":\"" + std::string(id) + "\"";
        if (!other("/stream/v1/own/file", want + "}", about, false))
            continue;
        size = int_member(about.data(), about.size(), "size", -1);
        if (size < 0 || size > puddle_files_max_size(ctx->config))
            continue;
        uint32_t count = puddle_file_chunk_count(size);
        std::string hex = str_member(about.data(), about.size(), "hashes", (size_t)count * 64 + 1);
        std::vector<unsigned char> hashes((size_t)count * 32);
        if (hex.size() != (size_t)count * 64 || puddle_hex_decode(hex.c_str(), hashes.data(), hashes.size()) != 0 ||
            puddle_files_fetch_begin(ctx->files, id, size, hashes.data(), count) != 0)
            continue;
        int64_t n;
        while (budget > 0 && (n = puddle_files_fetch_next(ctx->files, id)) >= 0) {
            std::string chunk;
            budget--;
            if (!other("/stream/v1/own/chunk", want + ",\"chunk\":" + std::to_string(n) + "}", chunk, true) ||
                puddle_files_fetch_put(ctx->files, id, (uint32_t)n, (const unsigned char *)chunk.data(), chunk.size()) != 0)
                break;
        }
        puddle_files_fetch_finish(ctx->files, id);
    }
    return budget;
}

std::mutex pulling; /* one pull at a time */

} // namespace

static int apply_index(puddle_ctx *ctx, const puddle_own_ask &other, const std::string &index, int chunks)
{
    puddle_account *a = puddle_account_of(ctx->storage);
    puddle_own_publish(ctx); /* what changed here, before what changed there arrives */
    std::vector<Day> mine = account_days(a);
    int added = 0;
    puddle_span list, item;
    size_t cur = 0;
    if (puddle_json_member(index.data(), index.size(), "account", &list) == 0) {
        std::vector<std::pair<std::string, std::string>> events;
        while (puddle_json_array_next(list, &cur, &item) == 1) {
            std::string day = str_member(item.p, item.len, "day"), hash = str_member(item.p, item.len, "hash");
            if (!day_ok(day) || std::any_of(mine.begin(), mine.end(), [&](const Day &d) { return d.day == day && d.hash == hash; }))
                continue;
            fetch_day(other, "", day, [&](std::string e, std::string sig) { events.emplace_back(std::move(e), std::move(sig)); });
        }
        std::vector<puddle_account_event> in;
        for (const auto &[e, sig] : events)
            in.push_back({ e.data(), e.size(), sig.c_str() });
        int n = puddle_account_merge(a, in.data(), in.size());
        if (n > 0) {
            added += n;
            puddle_streams_reload(ctx->streams); /* each keeps a copy of its records, and would write it back over these */
            if (ctx->assignments)
                puddle_assignments_reload(ctx->assignments);
            if (ctx->devices)
                puddle_devices_reload(ctx->devices);
        }
    }
    pull_groups(ctx, other, index);
    cur = 0;
    if (puddle_json_member(index.data(), index.size(), "chats", &list) == 0) {
        while (puddle_json_array_next(list, &cur, &item) == 1) {
            std::string chat = str_member(item.p, item.len, "chat"), day = str_member(item.p, item.len, "day"),
                        hash = str_member(item.p, item.len, "hash");
            char err2[200];
            puddle_chunk_list chunks;
            if (!day_ok(day) || puddle_store_chunks(ctx->store, chat.c_str(), &chunks, err2, sizeof err2) != 0)
                continue;
            bool same = false;
            for (size_t i = 0; i < chunks.count; i++)
                same = same || (day == chunks.items[i].day && hash == chunks.items[i].hash);
            puddle_chunk_list_free(&chunks);
            if (same)
                continue;
            fetch_day(other, chat, day, [&](const std::string &e, const std::string &sig) {
                char id[65];
                if (puddle_store_append(ctx->store, chat.c_str(), e.data(), e.size(), sig.empty() ? NULL : sig.c_str(), 0, id, err2,
                                        sizeof err2) == PUDDLE_APPEND_NEW) {
                    added++;
                    puddle_files_copied(ctx, chat.c_str(), e.data(), e.size(), id);
                }
            });
        }
    }
    puddle_own_apply(ctx, other);
    int left = pull_files(ctx, other, chunks);
    puddle_own_pull_pools(ctx, index, other, left);
    if (added)
        puddle_log(PUDDLE_LOG_INFO, "own devices: copied %d new event%s", added, added == 1 ? "" : "s");
    return added;
}

int puddle_own_pull(puddle_ctx *ctx, const char *address)
{
    std::lock_guard<std::mutex> hold(pulling);
    puddle_link link;
    char why[200];
    if (!ctx->storage || !ctx->store || puddle_link_parse(address, &link, why, sizeof why) != 0)
        return -1;
    std::string index, err;
    if (!ask(ctx, link.address, "/stream/v1/own/index", index_request(ctx), index, err)) {
        puddle_log(PUDDLE_LOG_DEBUG, "own devices: nothing from %s: %s", address, err.c_str());
        return -1;
    }
    const puddle_own_ask other = [&](const char *target, const std::string &body, std::string &out, bool binary) {
        std::string why;
        return ask(ctx, link.address, target, body, out, why, binary);
    };
    return apply_index(ctx, other, index, PULL_CHUNKS);
}

int puddle_own_pull_from(puddle_ctx *ctx, const puddle_own_ask &other, int chunks)
{
    std::lock_guard<std::mutex> hold(pulling);
    std::string index;
    if (!ctx->storage || !ctx->store || !other("/stream/v1/own/index", index_request(ctx), index, false))
        return -1;
    return apply_index(ctx, other, index, chunks);
}

int puddle_own_serve(puddle_ctx *ctx, const char *target, const std::string &body, std::string &out)
{
    const puddle_route *route = nullptr;
    for (size_t i = 0; !route && i < puddle_own_routes_count; i++)
        if (!strcmp(puddle_own_routes[i].path, target))
            route = &puddle_own_routes[i];
    for (size_t i = 0; !route && i < puddle_own_mirror_routes_count; i++)
        if (!strcmp(puddle_own_mirror_routes[i].path, target))
            route = &puddle_own_mirror_routes[i];
    if (!route)
        return 404;
    puddle_blob blob = {};
    puddle_call call = {};
    call.ctx = ctx;
    call.blob = &blob;
    call.body = (const unsigned char *)body.c_str();
    call.body_len = body.size();
    call.auth = PUDDLE_AUTH_SELF;
    char json[512];
    puddle_jw w;
    puddle_jw_init(&w, json, sizeof json);
    int status = route->fn(&call, &w);
    if (status == 200)
        out.assign((const char *)blob.data, blob.len);
    free(blob.data);
    return status;
}

int puddle_own_link(puddle_ctx *ctx, const char *address, char *err, size_t errlen)
{
    puddle_link link;
    if (puddle_link_parse(address, &link, err, errlen) != 0)
        return -1;
    std::string index, why;
    if (!ask(ctx, link.address, "/stream/v1/own/index", index_request(ctx), index, why)) {
        snprintf(err, errlen, "no Puddle of yours answered there (%s). Is it running, with the same identity?", why.c_str());
        return -1;
    }
    int theirs = (int)int_member(index.data(), index.size(), "history");
    if (!puddle_history_covered(ctx->config->history_days, &theirs, 1)) {
        snprintf(err, errlen, "one of your Puddles has to keep full history: set `history: full` on this one or that one");
        return -1;
    }
    puddle_span l;
    if (puddle_json_member(index.data(), index.size(), "levee", &l) != 0) {
        snprintf(err, errlen, "that Puddle isn't behind a Levee. More than one of your devices needs one: join a Levee there first");
        return -1;
    }
    puddle_levee_state lv;
    memset(&lv, 0, sizeof lv);
    puddle_link at;
    std::string where = str_member(l.p, l.len, "address"), id = str_member(l.p, l.len, "id"), key = str_member(l.p, l.len, "key"),
                seal = str_member(l.p, l.len, "seal"), user = str_member(l.p, l.len, "turn_user"), pass = str_member(l.p, l.len, "turn_pass");
    if (puddle_link_parse(where.c_str(), &at, err, errlen) != 0 || id.size() != 52 || !puddle_id_valid(id.c_str()) || key.size() != 64 ||
        seal.size() != 64 || puddle_hex_decode(key.c_str(), lv.key, 32) != 0 || puddle_hex_decode(seal.c_str(), lv.seal_key, 32) != 0) {
        snprintf(err, errlen, "what it said of its Levee makes no sense");
        return -1;
    }
    lv.joined = 1;
    lv.address = at.address;
    snprintf(lv.id, sizeof lv.id, "%s", id.c_str());
    lv.turn_port = (unsigned)int_member(l.p, l.len, "turn_port");
    snprintf(lv.turn_user, sizeof lv.turn_user, "%s", user.c_str());
    snprintf(lv.turn_pass, sizeof lv.turn_pass, "%s", pass.c_str());
    lv.joined_ms = puddle_ctx_now_ms(ctx);
    /* everything comes over before this device takes anything in: it must know the friends it will hear from */
    if (puddle_own_pull(ctx, address) < 0) {
        snprintf(err, errlen, "couldn't copy from that Puddle");
        return -1;
    }
    if (puddle_levee_save(ctx->storage, &lv) != 0) {
        snprintf(err, errlen, "cannot save the Levee");
        return -1;
    }
    return 0;
}

int puddle_own_others(const puddle_ctx *ctx)
{
    return ctx->storage && !devices(ctx).empty();
}

/* beside the identity it came with: an address, nothing secret */
#define LATER "identity/link-from"

int puddle_own_link_later(const puddle_config *cfg, const char *address)
{
    char err[300];
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, sizeof err);
    int rc = st ? puddle_blob_put(st, LATER, address, strlen(address)) : -1;
    puddle_storage_close(st);
    return rc;
}

static std::string later(const puddle_ctx *ctx)
{
    char *text = NULL;
    size_t n = 0;
    std::string out;
    if (ctx->storage && puddle_blob_get(ctx->storage, LATER, PUDDLE_ADDR_MAX - 1, &text, &n) == 0) {
        out.assign(text, n);
        free(text);
    }
    return out;
}

int puddle_own_link_waiting(const puddle_ctx *ctx)
{
    return !later(ctx).empty();
}

void puddle_own_tick(puddle_ctx *ctx)
{
    std::string from = later(ctx);
    if (!from.empty()) {
        char err[300];
        if (puddle_own_link(ctx, from.c_str(), err, sizeof err) == 0) {
            puddle_blob_remove(ctx->storage, LATER);
            puddle_log(PUDDLE_LOG_INFO, "linked: your other Puddle's chats are here, and you share its Levee");
        } else {
            puddle_log(PUDDLE_LOG_INFO, "not linked yet: %s", err);
        }
        return;
    }
    puddle_levee_state lv;
    if (!ctx->storage || !puddle_levee_current(&lv) || devices(ctx).empty())
        return;
    puddle_own_pull(ctx, lv.address.address);
}

const puddle_route puddle_own_routes[] = {
    { "POST", "/stream/v1/own/index",  PUDDLE_AUTH_SELF, 4096, index_post, NULL },
    { "POST", "/stream/v1/own/events", PUDDLE_AUTH_SELF, 4096, events_post, NULL },
    { "POST", "/stream/v1/own/group",  PUDDLE_AUTH_SELF, 4096, group_post, NULL },
    { "POST", "/stream/v1/own/files",  PUDDLE_AUTH_SELF, 4096, files_post, NULL },
    { "POST", "/stream/v1/own/file",   PUDDLE_AUTH_SELF, 4096, file_post, NULL },
    { "POST", "/stream/v1/own/chunk",  PUDDLE_AUTH_SELF, 4096, chunk_post, NULL },
};
const size_t puddle_own_routes_count = sizeof puddle_own_routes / sizeof puddle_own_routes[0];
