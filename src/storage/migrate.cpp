#include "storage/migrate.h"

#include "storage/files.h"
#include "storage/media.h"

#include "base/json.h"
#include "base/log.h"
#include "platform/clock.h"

#include <openssl/crypto.h>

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

constexpr size_t kLogMax = (size_t)64 * 1024 * 1024; /* a log longer than this is streamed like any other blob */
constexpr size_t kCopy = (size_t)1024 * 1024;

/* schema.json (storage/migrate.h) */
struct Schema {
    int version = -1, detected = -1, to = 0;
    std::string step, backup;
    bool clear = false;
};

int json_int(const char *raw, size_t n, const char *name, int dflt)
{
    puddle_span v;
    if (puddle_json_member(raw, n, name, &v) != 0 || v.len == 0 || v.len > 9)
        return dflt;
    int x = 0;
    for (size_t i = 0; i < v.len; i++) {
        if (v.p[i] < '0' || v.p[i] > '9')
            return dflt;
        x = x * 10 + (v.p[i] - '0');
    }
    return x;
}

std::string json_str(const char *raw, size_t n, const char *name)
{
    puddle_span v;
    char out[1024];
    if (puddle_json_member(raw, n, name, &v) != 0 || puddle_json_string(v, out, sizeof out) != 0)
        return "";
    return out;
}

/* false: none, or not one this can read (then it is worked out again, as if there were none) */
bool read_schema(puddle_storage *st, Schema &m)
{
    char *raw;
    size_t n;
    if (puddle_blob_get(st, PUDDLE_SCHEMA_FILE, 8192, &raw, &n) != 0)
        return false;
    m = Schema();
    m.version = json_int(raw, n, "version", -1);
    m.detected = json_int(raw, n, "detected", -1);
    m.to = json_int(raw, n, "to", 0);
    m.step = json_str(raw, n, "step");
    m.backup = json_str(raw, n, "backup");
    puddle_span v;
    m.clear = puddle_json_member(raw, n, "clear", &v) == 0 && v.len == 4 && memcmp(v.p, "true", 4) == 0;
    free(raw);
    if (m.to <= m.version)
        m.to = 0, m.step.clear();
    return m.version >= 0;
}

void quote(std::string &out, const std::string &s)
{
    out += '"';
    for (char c : s) {
        if (c == '"' || c == '\\')
            out += '\\';
        if ((unsigned char)c >= 0x20)
            out += c;
    }
    out += '"';
}

int write_schema(puddle_storage *st, const Schema &m, char *err, size_t errlen)
{
    std::string out = "{\"version\":" + std::to_string(m.version);
    if (m.detected >= 0)
        out += ",\"detected\":" + std::to_string(m.detected);
    if (!m.backup.empty()) {
        out += ",\"backup\":";
        quote(out, m.backup);
    }
    if (m.to > m.version) {
        out += ",\"to\":" + std::to_string(m.to) + ",\"step\":";
        quote(out, m.step);
    }
    if (m.clear)
        out += ",\"clear\":true";
    out += "}\n";
    if (puddle_blob_put(st, PUDDLE_SCHEMA_FILE, out.data(), out.size()) != 0) {
        seterr(err, errlen, "cannot write %s: %s", PUDDLE_SCHEMA_FILE, strerror(errno));
        return -1;
    }
    return 0;
}

/* every blob under `dir`, as paths in the data folder */
void all_blobs(puddle_storage *st, const std::string &dir, std::vector<std::string> &out)
{
    std::vector<std::pair<std::string, bool>> names;
    puddle_blob_list(
        st, dir.c_str(),
        [](void *u, const char *name, int is_folder) {
            ((std::vector<std::pair<std::string, bool>> *)u)->emplace_back(name, is_folder != 0);
            return 0;
        },
        &names);
    for (auto &[name, folder] : names) {
        std::string p = dir.empty() ? name : dir + "/" + name;
        if (folder)
            all_blobs(st, p, out);
        else
            out.push_back(p);
    }
}

/* every blob in the clear that should be encrypted, with its size: "<size> <path>" a line */
bool list_clear(puddle_storage *st, std::string &todo, char *err, size_t errlen)
{
    std::vector<std::string> all;
    all_blobs(st, "", all);
    for (const std::string &path : all) {
        int c = puddle_blob_in_clear(st, path.c_str());
        if (c < 0) {
            seterr(err, errlen, "cannot read %s: %s", path.c_str(), strerror(errno));
            return false;
        }
        if (c == 1) {
            int64_t sz = puddle_blob_size(st, path.c_str());
            todo += std::to_string(sz > 0 ? sz : 0) + " " + path + "\n";
        }
    }
    return true;
}

bool ends_with(const std::string &s, const char *tail)
{
    size_t n = strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

/* One blob in the clear, encrypted in its place (all or nothing, as any put). */
int seal_one(puddle_storage *st, const std::string &path, int64_t size)
{
    if (ends_with(path, ".jsonl") && size >= 0 && (uint64_t)size <= kLogMax) { /* a log: whole records only */
        char *raw;
        size_t n;
        if (puddle_blob_get(st, path.c_str(), kLogMax, &raw, &n) != 0)
            return -1;
        size_t keep = n;
        while (keep > 0 && raw[keep - 1] != '\n')
            keep--;
        if (keep < n)
            puddle_log(PUDDLE_LOG_WARN, "%s ended with an append that never finished (%zu bytes): left out", path.c_str(), n - keep);
        int rc = puddle_blob_put(st, path.c_str(), raw, keep);
        OPENSSL_cleanse(raw, n);
        free(raw);
        return rc;
    }
    puddle_reader *rd = puddle_blob_open(st, path.c_str());
    if (!rd)
        return -1;
    puddle_blob_writer *w = puddle_blob_create(st, path.c_str());
    if (!w) {
        puddle_reader_close(rd);
        return -1;
    }
    std::vector<unsigned char> buf(kCopy);
    int64_t total = puddle_reader_size(rd), at = 0;
    int rc = 0;
    while (rc == 0 && at < total) {
        int64_t got = puddle_reader_read(rd, at, buf.data(), buf.size());
        if (got <= 0 || puddle_blob_write(w, buf.data(), (size_t)got) != 0)
            rc = -1;
        else
            at += got;
    }
    puddle_reader_close(rd); /* before it is replaced */
    OPENSSL_cleanse(buf.data(), buf.size());
    if (rc != 0) {
        puddle_blob_abort(w);
        return -1;
    }
    return puddle_blob_commit(w);
}

struct Run {
    puddle_storage *st;
    puddle_store *store;
    const puddle_migrate_hooks *h;
    char *err;
    size_t errlen;
};

int report(const puddle_migrate_hooks *h, const char *stage, uint64_t done, uint64_t total)
{
    return h && h->progress ? h->progress(h->user, stage, done, total) : 0;
}

struct ChatProgress {
    const puddle_migrate_hooks *h;
    uint64_t done, total;
};

int chat_step(void *u)
{
    ChatProgress *s = (ChatProgress *)u;
    s->done++;
    return report(s->h, "chats", s->done < s->total ? s->done : s->total, s->total);
}

struct Count {
    size_t n = 0;
};

int count_one(void *user, const char *key, const char *data, size_t len)
{
    (void)key;
    (void)data;
    (void)len;
    ((Count *)user)->n++;
    return 0;
}

/* 1 to 2, "account": what state/ held, into the account log (the hooks', core/account_import.h), all as at the time the step
 * began, kept in upgrade.todo so a step carried on imports the same events */
int import_step(void *ctx, uint64_t done, uint64_t total)
{
    return report((const puddle_migrate_hooks *)ctx, "account", done, total);
}

int step_account(Run &r)
{
    if (puddle_legacy_state(r.st) == 0)
        return report(r.h, "account", 1, 1);
    if (!r.h || !r.h->import_state) {
        seterr(r.err, r.errlen, "this can't bring state/ into the account log");
        return -1;
    }
    int64_t ts = 0;
    char *raw;
    size_t n;
    if (puddle_blob_get(r.st, PUDDLE_SCHEMA_TODO, 64, &raw, &n) == 0) {
        ts = strtoll(raw, NULL, 10);
        free(raw);
    }
    if (ts <= 0) {
        ts = puddle_wall_ms();
        std::string t = std::to_string(ts) + "\n";
        if (puddle_blob_put(r.st, PUDDLE_SCHEMA_TODO, t.data(), t.size()) != 0) {
            seterr(r.err, r.errlen, "cannot write %s: %s", PUDDLE_SCHEMA_TODO, strerror(errno));
            return -1;
        }
    }
    puddle_log(PUDDLE_LOG_INFO, "bringing %zu record%s of state/ into the account log", puddle_legacy_state(r.st),
               puddle_legacy_state(r.st) == 1 ? "" : "s");
    return r.h->import_state(r.h->user, ts, import_step, (void *)r.h, r.err, r.errlen);
}

/* 0 to 1, "chats": each chat from the folder named by its id to its tag's (one at a time, each all or nothing; one moved already
 * isn't found again) */
int step_chats(Run &r)
{
    size_t n = r.store ? puddle_store_legacy_chats(r.store) : 0;
    if (n == 0)
        return report(r.h, "chats", 1, 1);
    ChatProgress p = { r.h, 0, n };
    if (report(r.h, "chats", 0, n))
        return 1;
    int rc = puddle_store_move_legacy_chats(r.store, chat_step, &p);
    if (rc < 0)
        seterr(r.err, r.errlen, "cannot move the chats to their new folders: %s", strerror(errno));
    return rc;
}

/* 0 to 1, "encrypt": the list of what is in the clear (made once, then kept in upgrade.todo), each looked at again and
 * encrypted if it still has to be */
int step_encrypt(Run &r)
{
    std::string todo;
    char *raw;
    size_t n;
    if (puddle_blob_get(r.st, PUDDLE_SCHEMA_TODO, (size_t)1 << 30, &raw, &n) == 0) {
        todo.assign(raw, n);
        OPENSSL_cleanse(raw, n);
        free(raw);
    } else {
        if (!list_clear(r.st, todo, r.err, r.errlen))
            return -1;
        if (puddle_blob_put(r.st, PUDDLE_SCHEMA_TODO, todo.data(), todo.size()) != 0) {
            seterr(r.err, r.errlen, "cannot write %s: %s", PUDDLE_SCHEMA_TODO, strerror(errno));
            return -1;
        }
    }
    std::vector<std::pair<uint64_t, std::string>> items;
    uint64_t total = 0, done = 0;
    for (size_t at = 0; at < todo.size();) {
        size_t nl = todo.find('\n', at), sp = todo.find(' ', at);
        if (nl == std::string::npos)
            break;
        if (sp != std::string::npos && sp < nl) {
            uint64_t size = strtoull(todo.c_str() + at, NULL, 10);
            items.emplace_back(size, todo.substr(sp + 1, nl - sp - 1));
            total += size;
        }
        at = nl + 1;
    }
    if (!items.empty())
        puddle_log(PUDDLE_LOG_INFO, "encrypting %zu file%s (%llu bytes) kept in the clear", items.size(), items.size() == 1 ? "" : "s",
                   (unsigned long long)total);
    if (report(r.h, "encrypt", 0, total))
        return 1;
    for (auto &[size, path] : items) {
        int c = puddle_blob_in_clear(r.st, path.c_str());
        if (c == 1 && seal_one(r.st, path, puddle_blob_size(r.st, path.c_str())) != 0) {
            seterr(r.err, r.errlen, "cannot encrypt %s: %s", path.c_str(), strerror(errno));
            return -1;
        }
        done += size;
        if (report(r.h, "encrypt", done < total ? done : total, total))
            return 1;
    }
    return 0;
}

/* 2 to 3, "names": records, files, media, then the hooks' (Ponds), each moved to its tag's name */
struct NameProgress {
    const puddle_migrate_hooks *h;
    uint64_t done, total;
};

int name_step(void *u)
{
    NameProgress *p = (NameProgress *)u;
    p->done++;
    return report(p->h, "names", p->done < p->total ? p->done : p->total, p->total);
}

int hook_names(const puddle_migrate_hooks *h)
{
    return h && h->count_names ? h->count_names(h->user) : 0;
}

int step_names(Run &r)
{
    uint64_t total = puddle_legacy_names(r.st) + (uint64_t)hook_names(r.h);
    if (total == 0)
        return report(r.h, "names", 1, 1);
    puddle_log(PUDDLE_LOG_INFO, "naming %llu file%s and folder%s by tags", (unsigned long long)total, total == 1 ? "" : "s",
               total == 1 ? "" : "s");
    NameProgress p = { r.h, 0, total };
    if (report(r.h, "names", 0, total))
        return 1;
    int rc = puddle_record_move_legacy(r.st, name_step, &p);
    const char *what = "records";
    if (rc == 0)
        rc = puddle_files_move_legacy(r.st, name_step, &p), what = "files";
    if (rc == 0)
        rc = puddle_media_move_legacy(r.st, name_step, &p), what = "pictures";
    if (rc < 0) {
        seterr(r.err, r.errlen, "cannot name the %s by their tags: %s", what, strerror(errno));
        return -1;
    }
    if (rc == 0 && r.h && r.h->move_names)
        rc = r.h->move_names(r.h->user, name_step, &p, r.err, r.errlen);
    return rc;
}

struct Step {
    const char *name;
    int (*run)(Run &);
    bool encrypts; /* done again after a start without the key ("clear") */
};

struct Upgrade {
    int to;
    std::vector<Step> steps;
};

/* upgrades[v] takes a folder from version v to v + 1 */
const std::vector<Upgrade> &upgrades()
{
    static const std::vector<Upgrade> all = {
        { 1, { { "chats", step_chats, true }, { "encrypt", step_encrypt, true } } },
        { 2, { { "account", step_account, false } } },
        { 3, { { "names", step_names, true } } }, /* again after a start without the key: it names them as before */
    };
    return all;
}

/* the steps of `u` from `from` (by name; "" or unknown: the first), each written down as it is begun; the list a step leaves
 * is dropped before the next */
int run_steps(Run &r, Schema &m, const Upgrade &u, const std::string &from, bool only_encrypting)
{
    size_t i = 0;
    while (i < u.steps.size() && !from.empty() && from != u.steps[i].name)
        i++;
    if (i == u.steps.size())
        i = 0;
    for (; i < u.steps.size(); i++) {
        const Step &s = u.steps[i];
        if (only_encrypting && !s.encrypts)
            continue;
        if (!only_encrypting && m.step != s.name) {
            m.step = s.name;
            if (write_schema(r.st, m, r.err, r.errlen) != 0)
                return -1;
        }
        int rc = s.run(r);
        if (rc != 0)
            return rc;
        if (puddle_blob_exists(r.st, PUDDLE_SCHEMA_TODO) == 1 && puddle_blob_remove(r.st, PUDDLE_SCHEMA_TODO) != 0) {
            seterr(r.err, r.errlen, "cannot remove %s: %s", PUDDLE_SCHEMA_TODO, strerror(errno));
            return -1;
        }
    }
    return 0;
}

} // namespace

extern "C" const char *const puddle_legacy_state_collections[] = { "streams", "people", "conversations", NULL };
extern "C" const char *const puddle_legacy_state_documents[] = { "blocks.tsv",        "read.tsv",           "invites.tsv",
                                                               "access-policy",     "devices.json",       "profile-places.tsv",
                                                               "stream-profiles.tsv", "calls.jsonl",      NULL };

extern "C" size_t puddle_legacy_state(puddle_storage *st)
{
    Count c;
    for (const char *const *coll = puddle_legacy_state_collections; *coll; coll++)
        puddle_record_each(st, *coll, count_one, &c);
    for (const char *const *doc = puddle_legacy_state_documents; *doc; doc++) {
        std::string path = std::string("state/") + *doc;
        if (puddle_blob_exists(st, path.c_str()) == 1)
            c.n++;
    }
    return c.n;
}

extern "C" size_t puddle_legacy_names(puddle_storage *st)
{
    int records = puddle_record_legacy_count(st), files = puddle_files_legacy_count(st), media = puddle_media_legacy_count(st);
    return (size_t)(records > 0 ? records : 0) + (size_t)files + (size_t)media;
}

extern "C" int puddle_migrate_detect_with(puddle_storage *st, puddle_store *store, const puddle_migrate_hooks *h, char *err, size_t errlen)
{
    if (store && puddle_store_legacy_chats(store) > 0)
        return 0;
    std::string clear;
    if (!list_clear(st, clear, err, errlen))
        return -1;
    if (!clear.empty())
        return 0;
    if (puddle_legacy_state(st))
        return 1;
    return puddle_legacy_names(st) + (size_t)hook_names(h) ? 2 : 3;
}

extern "C" int puddle_migrate_detect(puddle_storage *st, puddle_store *store, char *err, size_t errlen)
{
    return puddle_migrate_detect_with(st, store, NULL, err, errlen);
}

extern "C" int puddle_migrate_version(puddle_storage *st, int *to)
{
    Schema m;
    bool ok = read_schema(st, m);
    if (to)
        *to = ok ? m.to : 0;
    return ok ? m.version : -1;
}

extern "C" int puddle_migrate(puddle_storage *st, puddle_store *store, const puddle_migrate_hooks *h, char *backup_path,
                              size_t pathlen, char *err, size_t errlen)
{
    if (backup_path && pathlen)
        backup_path[0] = '\0';
    if (!puddle_storage_keyed(st)) {
        seterr(err, errlen, "the data folder isn't unlocked");
        return -1;
    }
    Run r = { st, store, h, err, errlen };
    Schema m;
    if (!read_schema(st, m)) { /* a folder from before schema.json: which version it is in, written down */
        int v = puddle_migrate_detect_with(st, store, h, err, errlen);
        if (v < 0)
            return -1;
        m = Schema();
        m.version = m.detected = v;
        if (write_schema(st, m, err, errlen) != 0)
            return -1;
        puddle_log(PUDDLE_LOG_INFO, "this data folder is in format version %d%s", v, v < PUDDLE_SCHEMA_VERSION ? ": upgrading it" : "");
    }
    if (m.version > PUDDLE_SCHEMA_VERSION) {
        seterr(err, errlen, "this data folder is in format version %d, newer than this Puddle knows (%d)", m.version,
               PUDDLE_SCHEMA_VERSION);
        return -1;
    }
    bool backed_up = false;
    while (m.version < PUDDLE_SCHEMA_VERSION) {
        const Upgrade &u = upgrades()[(size_t)m.version];
        std::string from;
        if (m.to == u.to) { /* begun already: carried on, with the backup made then */
            from = m.step;
            puddle_log(PUDDLE_LOG_INFO, "carrying on upgrading this data folder to version %d, from \"%s\"", u.to, from.c_str());
            backed_up = true; /* the backup made then holds the folder as it was before the upgrades after this one too */
        } else {
            if (puddle_blob_exists(st, PUDDLE_SCHEMA_TODO) == 1)
                puddle_blob_remove(st, PUDDLE_SCHEMA_TODO); /* not this upgrade's */
            bool now = !backed_up; /* one backup a run: the first holds the folder as it was before every upgrade after it */
            if (now) {
                if (report(h, "backup", 0, 1))
                    return 1;
                m.backup.clear();
                if (h && h->backup) {
                    char path[1024] = "";
                    if (h->backup(h->user, u.to, path, sizeof path, err, errlen) != 0)
                        return -1;
                    m.backup = path;
                    puddle_log(PUDDLE_LOG_INFO, "a backup of everything from before is in %s", path);
                }
                backed_up = true;
            }
            m.to = u.to;
            m.step = u.steps.front().name;
            if (write_schema(st, m, err, errlen) != 0)
                return -1;
            if (now && report(h, "backup", 1, 1))
                return 1;
        }
        if (backup_path && pathlen)
            snprintf(backup_path, pathlen, "%s", m.backup.c_str());
        int rc = run_steps(r, m, u, from, false);
        if (rc != 0)
            return rc;
        m.version = u.to;
        m.to = 0;
        m.step.clear();
        m.clear = false; /* the steps encrypted all there was */
        if (write_schema(st, m, err, errlen) != 0)
            return -1;
        puddle_log(PUDDLE_LOG_INFO, "this data folder is in format version %d now", m.version);
    }
    if (m.clear) { /* a start without the key since: what it wrote in the clear, encrypted */
        for (const Upgrade &u : upgrades()) {
            int rc = run_steps(r, m, u, "", true);
            if (rc != 0)
                return rc;
        }
        m.clear = false;
        if (write_schema(st, m, err, errlen) != 0)
            return -1;
    }
    return 0;
}

extern "C" void puddle_migrate_unkeyed(puddle_storage *st)
{
    Schema m;
    if (puddle_blob_exists(st, PUDDLE_SCHEMA_TODO) == 1)
        puddle_blob_remove(st, PUDDLE_SCHEMA_TODO); /* what it writes now isn't on it */
    if (read_schema(st, m) && !m.clear) {
        m.clear = true;
        write_schema(st, m, NULL, 0);
    }
}
