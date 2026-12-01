#include "storage/migrate.h"

#include "base/json.h"
#include "base/log.h"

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

struct Marker {
    bool done = false;
    std::string backup;
};

bool read_marker(puddle_storage *st, Marker &m)
{
    char *raw;
    size_t n;
    if (puddle_blob_get(st, PUDDLE_MIGRATION_FILE, 4096, &raw, &n) != 0)
        return false;
    puddle_span v;
    char path[1024];
    int done = 0;
    if (puddle_json_member(raw, n, "done", &v) == 0)
        done = v.len == 4 && memcmp(v.p, "true", 4) == 0;
    if (puddle_json_member(raw, n, "backup", &v) == 0 && puddle_json_string(v, path, sizeof path) == 0)
        m.backup = path;
    m.done = done;
    free(raw);
    return true;
}

int write_marker(puddle_storage *st, const Marker &m)
{
    std::string out = "{\"done\":";
    out += m.done ? "true" : "false";
    out += ",\"backup\":\"";
    for (char c : m.backup) {
        if (c == '"' || c == '\\')
            out += '\\';
        if ((unsigned char)c >= 0x20)
            out += c;
    }
    out += "\"}\n";
    return puddle_blob_put(st, PUDDLE_MIGRATION_FILE, out.data(), out.size());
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

struct Pending {
    std::vector<std::string> paths;
    uint64_t bytes = 0;
};

bool in_clear(puddle_storage *st, Pending &p, char *err, size_t errlen)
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
            p.paths.push_back(path);
            int64_t sz = puddle_blob_size(st, path.c_str());
            p.bytes += sz > 0 ? (uint64_t)sz : 0;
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

struct Step {
    const puddle_migrate_hooks *h;
    uint64_t done, total;
};

int chat_step(void *u)
{
    Step *s = (Step *)u;
    s->done++;
    return s->h && s->h->progress ? s->h->progress(s->h->user, "chats", s->done < s->total ? s->done : s->total, s->total) : 0;
}

int report(const puddle_migrate_hooks *h, const char *stage, uint64_t done, uint64_t total)
{
    return h && h->progress ? h->progress(h->user, stage, done, total) : 0;
}

} // namespace

extern "C" int puddle_migrate(puddle_storage *st, puddle_store *store, const puddle_migrate_hooks *h, char *backup_path,
                              size_t pathlen, char *err, size_t errlen)
{
    if (backup_path && pathlen)
        backup_path[0] = '\0';
    if (!puddle_storage_keyed(st)) {
        seterr(err, errlen, "the data folder isn't unlocked");
        return -1;
    }
    Marker m;
    bool had = read_marker(st, m);
    if (had && m.done)
        return 0;

    size_t chats = store ? puddle_store_legacy_chats(store) : 0;
    Pending p;
    if (!in_clear(st, p, err, errlen))
        return -1;
    if (chats == 0 && p.paths.empty()) {
        m.done = true;
        if (write_marker(st, m) != 0) {
            seterr(err, errlen, "cannot write %s: %s", PUDDLE_MIGRATION_FILE, strerror(errno));
            return -1;
        }
        return 0;
    }
    puddle_log(PUDDLE_LOG_INFO, "encrypting what this Puddle kept before: %zu chat%s to move, %zu file%s (%llu bytes) to encrypt", chats,
               chats == 1 ? "" : "s", p.paths.size(), p.paths.size() == 1 ? "" : "s", (unsigned long long)p.bytes);

    /* the backup, before anything changes */
    if (!had && h && h->backup) {
        if (report(h, "backup", 0, 1))
            return 1;
        char path[1024] = "";
        if (h->backup(h->user, path, sizeof path, err, errlen) != 0)
            return -1;
        m.backup = path;
        puddle_log(PUDDLE_LOG_INFO, "a backup of everything from before is in %s", path);
    }
    if (!had && write_marker(st, m) != 0) {
        seterr(err, errlen, "cannot write %s: %s", PUDDLE_MIGRATION_FILE, strerror(errno));
        return -1;
    }
    if (backup_path && pathlen)
        snprintf(backup_path, pathlen, "%s", m.backup.c_str());
    if (report(h, "backup", 1, 1))
        return 1;

    /* the chats, to their tags' folders; then whatever they moved is still in the clear, so it is counted again */
    if (chats) {
        Step s = { h, 0, chats };
        int rc = puddle_store_move_legacy_chats(store, chat_step, &s);
        if (rc != 0) {
            if (rc < 0)
                seterr(err, errlen, "cannot move the chats to their new folders: %s", strerror(errno));
            return rc;
        }
        p = Pending();
        if (!in_clear(st, p, err, errlen))
            return -1;
    }

    uint64_t done = 0;
    if (report(h, "encrypt", 0, p.bytes))
        return 1;
    for (const std::string &path : p.paths) {
        int64_t size = puddle_blob_size(st, path.c_str());
        if (puddle_blob_in_clear(st, path.c_str()) == 1 && seal_one(st, path, size) != 0) {
            seterr(err, errlen, "cannot encrypt %s: %s", path.c_str(), strerror(errno));
            return -1;
        }
        done += size > 0 ? (uint64_t)size : 0;
        if (report(h, "encrypt", done < p.bytes ? done : p.bytes, p.bytes))
            return 1;
    }

    m.done = true;
    if (write_marker(st, m) != 0) {
        seterr(err, errlen, "cannot write %s: %s", PUDDLE_MIGRATION_FILE, strerror(errno));
        return -1;
    }
    puddle_log(PUDDLE_LOG_INFO, "everything this Puddle keeps is encrypted now");
    return 0;
}

extern "C" void puddle_migrate_unkeyed(puddle_storage *st)
{
    if (puddle_blob_exists(st, PUDDLE_MIGRATION_FILE) == 1)
        puddle_blob_remove(st, PUDDLE_MIGRATION_FILE);
}
