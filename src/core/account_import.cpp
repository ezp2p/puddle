#include "core/account_import.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "core/account.h"
#include "core/devices.h"
#include "core/identity.h"
#include "core/link.h"
#include "core/profile.h"
#include "storage/migrate.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace {

void seterr(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || !errlen)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

struct Ctx {
    puddle_storage *st;
    puddle_account *a;
    int64_t ts;
    bool failed = false;
};

std::string quoted(const std::string &s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\')
            out += '\\';
        if ((unsigned char)c >= 0x20)
            out += c;
    }
    return out + "\"";
}

bool put(Ctx &c, const char *kind, const std::string &key, const std::string &json)
{
    if (puddle_account_import(c.a, kind, key.c_str(), json.data(), json.size(), c.ts) == 0)
        return true;
    c.failed = true;
    return false;
}

/* the lines of a document, each split at its tabs */
std::vector<std::vector<std::string>> rows(const char *text, size_t len)
{
    std::vector<std::vector<std::string>> out;
    std::string line;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || text[i] == '\n') {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty()) {
                std::vector<std::string> cols;
                size_t at = 0, tab;
                while ((tab = line.find('\t', at)) != std::string::npos) {
                    cols.push_back(line.substr(at, tab - at));
                    at = tab + 1;
                }
                cols.push_back(line.substr(at));
                out.push_back(cols);
            }
            line.clear();
        } else {
            line += text[i];
        }
    }
    return out;
}

bool digits(const std::string &s)
{
    if (s.empty() || s.size() > 18)
        return false;
    for (char ch : s)
        if (ch < '0' || ch > '9')
            return false;
    return true;
}

/* one record of a collection: false if it can't be read as one */
bool import_record(Ctx &c, const char *coll, const char *key, const char *text, size_t len)
{
    if (!puddle_json_valid_object(text, len))
        return false;
    if (!strcmp(coll, "streams"))
        return put(c, "stream", key, std::string(text, len));
    if (!strcmp(coll, "people"))
        return put(c, "person", key, std::string(text, len));
    /* conversations: only when the owner had read it */
    puddle_span v;
    int64_t at = 0;
    char chat[128], kind[16];
    if (puddle_json_member(text, len, "read_at", &v) != 0 || puddle_json_int64(v, &at) != 0 ||
        puddle_json_member(text, len, "chat", &v) != 0 || puddle_json_string(v, chat, sizeof chat) != 0 ||
        puddle_json_member(text, len, "kind", &v) != 0 || puddle_json_string(v, kind, sizeof kind) != 0)
        return false;
    if (at <= 0)
        return true;
    return put(c, "read", key, "{\"at\":" + std::to_string(at) + ",\"chat\":" + quoted(chat) + ",\"kind\":" + quoted(kind) + "}");
}

/* one single document: false if it can't be read as what it should be */
bool import_document(Ctx &c, const char *name, const char *text, size_t len)
{
    std::string n = name;
    if (n == "blocks.tsv" || n == "read.tsv") {
        for (auto &r : rows(text, len))
            if (r.size() == 2 && puddle_id_valid(r[0].c_str()) && digits(r[1]))
                put(c, n == "blocks.tsv" ? "block" : "stream-read", r[0], n == "blocks.tsv" ? "{\"ts\":" + r[1] + "}" : "{\"at\":" + r[1] + "}");
        return true;
    }
    if (n == "invites.tsv") {
        for (auto &r : rows(text, len))
            if (r.size() == 4 && digits(r[1]) && digits(r[2]) && digits(r[3]) && r[0].size() < 64)
                put(c, "invite", r[0], "{\"created\":" + r[1] + ",\"expires\":" + r[2] + ",\"uses\":" + r[3] + "}");
        return true;
    }
    if (n == "access-policy") {
        std::string word(text, len);
        while (!word.empty() && (word.back() == '\n' || word.back() == '\r' || word.back() == ' '))
            word.pop_back();
        return word.find_first_of("\"\\\n") != std::string::npos || put(c, "setting", "access-policy", "{\"value\":" + quoted(word) + "}");
    }
    if (n == "devices.json") {
        puddle_span arr, item, v;
        if (!puddle_json_valid_object(text, len) || puddle_json_member(text, len, "devices", &arr) != 0)
            return false;
        size_t cur = 0;
        int r;
        while ((r = puddle_json_array_next(arr, &cur, &item)) == 1) {
            char hex[80];
            unsigned char pub[32];
            char id[PUDDLE_DEVICE_ID_LEN + 1];
            if (puddle_json_member(item.p, item.len, "key", &v) != 0 || puddle_json_string(v, hex, sizeof hex) != 0 || strlen(hex) != 64 ||
                puddle_hex_decode(hex, pub, 32) != 0)
                return false;
            puddle_device_id(pub, id);
            put(c, "device", id, std::string(item.p, item.len));
        }
        return r == 0;
    }
    if (n == "profile-places.tsv" || n == "stream-profiles.tsv") {
        bool old = n == "stream-profiles.tsv";
        for (auto &r : rows(text, len)) {
            char place[PUDDLE_PLACE_MAX];
            if (r.size() != 2 || !puddle_profile_id_valid(r[1].c_str()))
                continue;
            if (old ? puddle_place_dm(r[0].c_str(), place) != 0
                    : r[0].size() >= sizeof place || !puddle_place_valid(r[0].c_str()) || snprintf(place, sizeof place, "%s", r[0].c_str()) < 0)
                continue;
            put(c, "place", place, "{\"profile\":" + quoted(r[1]) + "}");
        }
        return true;
    }
    if (n == "calls.jsonl") {
        size_t at = 0;
        while (at < len) {
            const char *line = text + at;
            const char *nl = (const char *)memchr(line, '\n', len - at);
            size_t l = nl ? (size_t)(nl - line) : len - at;
            at += l + 1;
            puddle_span v;
            char id[80];
            if (l && puddle_json_valid_object(line, l) && puddle_json_member(line, l, "id", &v) == 0 && puddle_json_string(v, id, sizeof id) == 0 &&
                id[0])
                put(c, "call", id, std::string(line, l));
        }
        return true;
    }
    return true;
}

/* where something of state/ that can't be read goes: the trash, named for where it was */
void to_trash(puddle_storage *st, const std::string &path)
{
    std::string name;
    for (char ch : path)
        name += ch == '/' ? std::string("--") : std::string(1, ch);
    std::string to = std::string(PUDDLE_TRASH_DIR "/") + name;
    for (int i = 2; puddle_blob_exists(st, to.c_str()) != 0; i++)
        to = std::string(PUDDLE_TRASH_DIR "/") + name + "-" + std::to_string(i);
    if (puddle_blob_move(st, path.c_str(), to.c_str()) == 0)
        puddle_log(PUDDLE_LOG_WARN, "%s could not be read into the account log: it is in %s", path.c_str(), to.c_str());
    else
        puddle_log(PUDDLE_LOG_WARN, "%s could not be read into the account log, nor moved to the trash", path.c_str());
}

int collect_key(void *user, const char *key, const char *data, size_t len)
{
    (void)data;
    (void)len;
    ((std::vector<std::string> *)user)->push_back(key);
    return 0;
}

} // namespace

extern "C" int puddle_account_import_state(puddle_storage *st, int64_t ts, int (*step)(void *ctx, uint64_t done, uint64_t total),
                                           void *ctx, char *err, size_t errlen)
{
    Ctx c;
    c.st = st;
    c.a = puddle_account_of(st);
    c.ts = ts;
    if (!c.a) {
        seterr(err, errlen, "cannot read the account log: %s", strerror(errno));
        return -1;
    }
    /* everything there is to do, first, so the progress can say how far */
    struct Item {
        const char *coll; /* NULL: a document */
        std::string key;
    };
    std::vector<Item> items;
    for (const char *const *coll = puddle_legacy_state_collections; *coll; coll++) {
        std::vector<std::string> keys;
        puddle_record_each(st, *coll, collect_key, &keys);
        for (auto &k : keys)
            items.push_back({ *coll, k });
    }
    for (const char *const *doc = puddle_legacy_state_documents; *doc; doc++) {
        std::string path = std::string("state/") + *doc;
        if (puddle_blob_exists(st, path.c_str()) == 1)
            items.push_back({ NULL, *doc });
    }
    /* the choices made before groups are only read when there are none from after them */
    bool places = false, old_places = false;
    for (auto &i : items)
        if (!i.coll)
            places |= i.key == "profile-places.tsv", old_places |= i.key == "stream-profiles.tsv";

    uint64_t done = 0;
    for (auto &i : items) {
        const char *coll = i.coll ? i.coll : "state";
        std::string path = i.coll ? std::string("state/") + i.coll + "/" + i.key + ".json" : "state/" + i.key;
        char *text;
        size_t len;
        int got = puddle_record_get(st, coll, i.key.c_str(), &text, &len);
        if (got < 0) {
            seterr(err, errlen, "cannot read %s: %s", path.c_str(), strerror(errno));
            return -1;
        }
        if (got == 0) {
            bool ok = (!i.coll && i.key == "stream-profiles.tsv" && places && old_places)
                          ? true /* superseded */
                          : i.coll ? import_record(c, i.coll, i.key.c_str(), text, len) : import_document(c, i.key.c_str(), text, len);
            free(text);
            if (c.failed) {
                seterr(err, errlen, "cannot keep %s in the account log: %s", path.c_str(), strerror(errno));
                return -1;
            }
            if (!ok)
                to_trash(st, path);
            else if (puddle_record_remove(st, coll, i.key.c_str()) != 0) {
                seterr(err, errlen, "cannot remove %s: %s", path.c_str(), strerror(errno));
                return -1;
            }
        }
        done++;
        if (step && step(ctx, done, items.size()))
            return 1;
    }
    return 0;
}
