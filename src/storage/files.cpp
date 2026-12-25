#include "storage/files.h"

#include "platform/fsutil.h"
#include "base/hash.h"

#include <openssl/rand.h>

#include <errno.h>
#include <mutex>
#include <set>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

struct puddle_files {
    puddle_storage *st;
    bool own_st = false;
    std::string dir, partial, uploads, refs, notes; /* "files", and its folders: blobs in `st` */
    std::mutex mu;
    std::unordered_map<std::string, int64_t> touched; /* upload token -> when a chunk last came (0: not since we started) */
};

static int hex_ok(const char *s, size_t n)
{
    if (!s || strlen(s) != n)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return 1;
}

int puddle_file_id_valid(const char *id) { return hex_ok(id, PUDDLE_FILE_ID_LEN); }
int puddle_upload_token_valid(const char *token) { return hex_ok(token, PUDDLE_UPLOAD_TOKEN_LEN); }

uint32_t puddle_file_chunk_count(int64_t size)
{
    return size <= 0 ? 0 : (uint32_t)((size + PUDDLE_FILE_CHUNK - 1) / PUDDLE_FILE_CHUNK);
}

size_t puddle_file_chunk_len(int64_t size, uint32_t n)
{
    int64_t start = (int64_t)n * PUDDLE_FILE_CHUNK;
    if (start >= size)
        return 0;
    return (size_t)(size - start < PUDDLE_FILE_CHUNK ? size - start : PUDDLE_FILE_CHUNK);
}

/* ---------------------------------------------------------------- small helpers */

/* All of these are blobs in the Puddle's storage (storage/storage.h), so they are encrypted with everything else. A file's
 * chunks are written and read in place (puddle_blob_write_at): PUDDLE_FILE_CHUNK is a whole number of pieces, so a download
 * that arrives in any order is laid out on disk as a file written whole. */
static_assert(PUDDLE_FILE_CHUNK % PUDDLE_BLOB_PIECE == 0, "a chunk is whole pieces");

/* the whole of a small blob (at most `max` bytes); empty on failure */
static std::string slurp(puddle_files *f, const std::string &path, size_t max)
{
    std::string out;
    char *data;
    size_t len;
    if (puddle_blob_get(f->st, path.c_str(), max, &data, &len) == 0) {
        out.assign(data, len);
        free(data);
    }
    return out;
}

static int put_small(puddle_files *f, const std::string &path, const void *data, size_t len)
{
    return puddle_blob_put(f->st, path.c_str(), data, len);
}

static int64_t read_size(puddle_files *f, const std::string &path)
{
    std::string s = slurp(f, path, 32);
    if (s.empty())
        return -1;
    char *end;
    long long v = strtoll(s.c_str(), &end, 10);
    return end != s.c_str() && v > 0 && v <= PUDDLE_FILE_HARD_MAX ? (int64_t)v : -1;
}

static int write_size(puddle_files *f, const std::string &path, int64_t size)
{
    char buf[32];
    int n = snprintf(buf, sizeof buf, "%lld", (long long)size);
    return put_small(f, path, buf, (size_t)n);
}

/* write `len` bytes at `offset` of the blob at `path` (made if missing) */
static int write_at(puddle_files *f, const std::string &path, int64_t offset, const unsigned char *data, size_t len)
{
    return puddle_blob_write_at(f->st, path.c_str(), offset, data, len);
}

/* `len` bytes at `offset` of the blob at `path` (malloc'd): 0, 1 none, -1 */
static int read_at(puddle_files *f, const std::string &path, int64_t offset, size_t len, unsigned char **out)
{
    unsigned char *buf = (unsigned char *)malloc(len ? len : 1);
    if (!buf)
        return -1;
    int rc = puddle_blob_read_at(f->st, path.c_str(), offset, len, buf);
    if (rc != 0) {
        free(buf);
        return rc;
    }
    *out = buf;
    return 0;
}

/* the size of a whole file, or -1 if it is not one */
static int64_t whole_size(puddle_files *f, const std::string &path)
{
    return puddle_blob_exists(f->st, path.c_str()) == 1 ? puddle_blob_size(f->st, path.c_str()) : -1;
}

static bool is_blob(puddle_files *f, const std::string &path)
{
    return puddle_blob_exists(f->st, path.c_str()) == 1;
}

static void remove_blob(puddle_files *f, const std::string &path, int *rc = nullptr)
{
    if (puddle_blob_remove(f->st, path.c_str()) != 0 && rc)
        *rc = -1;
}

/* the names in a folder */
static std::vector<std::pair<std::string, bool>> names_in(puddle_files *f, const std::string &dir)
{
    std::vector<std::pair<std::string, bool>> out;
    puddle_blob_list(
        f->st, dir.c_str(),
        [](void *u, const char *name, int is_folder) {
            ((std::vector<std::pair<std::string, bool>> *)u)->emplace_back(name, is_folder != 0);
            return 0;
        },
        &out);
    return out;
}

/* A file's blobs in `folder`, named by the tag of its id once the history key is there (kind "file"), so a known file's
 * hash doesn't show it is here; by the id without the key (and from before format version 3, until moved). */
static std::string at(puddle_files *f, const std::string &folder, const std::string &id)
{
    char tag[PUDDLE_TAG_LEN + 1];
    if (puddle_storage_tag(f->st, "file", id.c_str(), tag) != 0)
        return folder + "/" + id;
    std::string tagged = folder + "/" + tag, legacy = folder + "/" + id;
    if (puddle_blob_exists(f->st, tagged.c_str()) != 1 && puddle_blob_exists(f->st, legacy.c_str()) == 1)
        return legacy; /* not moved yet (an upgrade that failed: storage/migrate.h): used where it is */
    return tagged;
}

/* The ids of the files here are listed in the records of collection "files" (storage.h: named by tag too), since their
 * blobs' names no longer say them. Written before a file's first blob, taken away after its last. */
#define LIST "files"

static int listed(puddle_files *f, const char *id)
{
    return puddle_storage_keyed(f->st) ? puddle_record_put(f->st, LIST, id, "", 0) : 0;
}

/* the id the chunk hashes make */
static void id_of(const unsigned char *hashes, uint32_t count, char id[PUDDLE_FILE_ID_LEN + 1])
{
    puddle_sha256_hex(hashes, (size_t)count * 32, id);
}

/* ---------------------------------------------------------------- open */

puddle_files *puddle_files_open_with(puddle_storage *st, char *err, size_t errlen)
{
    puddle_files *f = new (std::nothrow) puddle_files();
    if (!f) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    f->st = st;
    f->dir = "files";
    f->partial = f->dir + "/partial";
    f->uploads = f->dir + "/uploads";
    f->refs = f->dir + "/refs";
    f->notes = f->dir + "/notes";
    for (const auto &[name, folder] : names_in(f, f->uploads)) /* uploads from before a restart: counted from now */
        if (!folder && name.size() == PUDDLE_UPLOAD_TOKEN_LEN + 5 && !name.compare(PUDDLE_UPLOAD_TOKEN_LEN, 5, ".size"))
            f->touched[name.substr(0, PUDDLE_UPLOAD_TOKEN_LEN)] = 0;
    return f;
}

puddle_files *puddle_files_open(const char *data_dir, char *err, size_t errlen)
{
    puddle_storage *st = puddle_storage_open_files(data_dir, err, errlen);
    if (!st)
        return NULL;
    puddle_files *f = puddle_files_open_with(st, err, errlen);
    if (!f) {
        puddle_storage_close(st);
        return NULL;
    }
    f->own_st = true;
    return f;
}

void puddle_files_close(puddle_files *f)
{
    if (f && f->own_st)
        puddle_storage_close(f->st);
    delete f;
}

/* ---------------------------------------------------------------- what is here */

puddle_file_state puddle_files_state(puddle_files *f, const char *id, int64_t *size, int64_t *have)
{
    if (size) *size = 0;
    if (have) *have = 0;
    if (!puddle_file_id_valid(id))
        return PUDDLE_FILE_ABSENT;
    std::lock_guard<std::mutex> hold(f->mu);
    int64_t whole = whole_size(f, at(f, f->dir, id));
    if (whole >= 0) {
        if (size) *size = whole;
        if (have) *have = whole;
        return PUDDLE_FILE_WHOLE;
    }
    std::string p = at(f, f->partial, id);
    int64_t sz = read_size(f, p + ".size");
    if (sz < 0)
        return PUDDLE_FILE_ABSENT;
    std::string map = slurp(f, p + ".have", puddle_file_chunk_count(sz));
    int64_t got = 0;
    for (uint32_t i = 0; i < map.size(); i++)
        if (map[i] == 1)
            got += (int64_t)puddle_file_chunk_len(sz, i);
    if (size) *size = sz;
    if (have) *have = got;
    return PUDDLE_FILE_PARTIAL;
}

puddle_reader *puddle_files_reader(puddle_files *f, const char *id)
{
    if (!puddle_file_id_valid(id))
        return NULL;
    std::string p = at(f, f->dir, id);
    return is_blob(f, p) ? puddle_blob_open(f->st, p.c_str()) : NULL;
}

int puddle_files_chunk_list(puddle_files *f, const char *id, int64_t *size, unsigned char **hashes, uint32_t *count)
{
    if (!puddle_file_id_valid(id))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string base = at(f, f->dir, id);
    int64_t sz = whole_size(f, base);
    if (sz < 0) {
        base = at(f, f->partial, id);
        sz = read_size(f, base + ".size");
    }
    if (sz <= 0)
        return 1;
    uint32_t n = puddle_file_chunk_count(sz);
    std::string list = slurp(f, base + ".chunks", (size_t)n * 32);
    if (list.size() != (size_t)n * 32)
        return 1;
    *hashes = (unsigned char *)malloc(list.size());
    if (!*hashes)
        return 1;
    memcpy(*hashes, list.data(), list.size());
    *size = sz;
    *count = n;
    return 0;
}

int puddle_files_read_chunk(puddle_files *f, const char *id, uint32_t n, unsigned char **data, size_t *len)
{
    if (!puddle_file_id_valid(id))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = at(f, f->dir, id);
    int64_t sz = whole_size(f, p);
    if (sz < 0) { /* a download that may have this chunk already */
        p = at(f, f->partial, id);
        sz = read_size(f, p + ".size");
        std::string map = slurp(f, p + ".have", puddle_file_chunk_count(sz > 0 ? sz : 0));
        if (sz <= 0 || n >= map.size() || map[n] != 1)
            return 1;
    }
    if (n >= puddle_file_chunk_count(sz))
        return 1;
    *len = puddle_file_chunk_len(sz, n);
    return read_at(f, p, (int64_t)n * PUDDLE_FILE_CHUNK, *len, data);
}

int puddle_files_remove(puddle_files *f, const char *id)
{
    if (!puddle_file_id_valid(id))
        return 0;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string w = at(f, f->dir, id), p = at(f, f->partial, id);
    int rc = 0;
    for (const std::string &x : { w, w + ".chunks", p, p + ".chunks", p + ".have", p + ".size", at(f, f->notes, id) })
        remove_blob(f, x, &rc);
    if (rc == 0 && puddle_record_remove(f->st, LIST, id) != 0)
        rc = -1;
    return rc;
}

void puddle_files_each(puddle_files *f, puddle_file_fn fn, void *user)
{
    std::vector<std::pair<std::string, puddle_file_state>> all;
    {
        std::lock_guard<std::mutex> hold(f->mu);
        std::set<std::string> seen;
        for (int pass = 0; pass < 2; pass++) /* kept by their ids */
            for (const auto &[name, folder] : names_in(f, pass ? f->partial : f->dir))
                if (!folder && puddle_file_id_valid(name.c_str()) && seen.insert(name).second)
                    all.emplace_back(name, pass ? PUDDLE_FILE_PARTIAL : PUDDLE_FILE_WHOLE);
        std::vector<std::string> ids; /* and by their tags */
        puddle_record_each(
            f->st, LIST,
            [](void *u, const char *key, const char *, size_t) {
                ((std::vector<std::string> *)u)->push_back(key);
                return 0;
            },
            &ids);
        for (const auto &id : ids) {
            if (!puddle_file_id_valid(id.c_str()) || !seen.insert(id).second)
                continue;
            if (is_blob(f, at(f, f->dir, id)))
                all.emplace_back(id, PUDDLE_FILE_WHOLE);
            else if (is_blob(f, at(f, f->partial, id) + ".size"))
                all.emplace_back(id, PUDDLE_FILE_PARTIAL);
            else
                puddle_record_remove(f->st, LIST, id.c_str()); /* listed, but nothing left: a removal cut short */
        }
    }
    for (const auto &e : all)
        if (fn(user, e.first.c_str(), e.second))
            break;
}

/* ---------------------------------------------------------------- fetching */

int puddle_files_fetch_begin(puddle_files *f, const char *id, int64_t size, const unsigned char *hashes, uint32_t count)
{
    if (!puddle_file_id_valid(id) || size <= 0 || size > PUDDLE_FILE_HARD_MAX || count != puddle_file_chunk_count(size))
        return -1;
    char made[PUDDLE_FILE_ID_LEN + 1];
    id_of(hashes, count, made);
    if (strcmp(made, id) != 0)
        return -1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = at(f, f->partial, id);
    if (is_blob(f, at(f, f->dir, id)) || read_size(f, p + ".size") > 0)
        return 0; /* here, or on its way */
    std::string none((size_t)count, '\0');
    if (listed(f, id) != 0)
        return -1;
    if (put_small(f, p + ".chunks", hashes, (size_t)count * 32) != 0 || put_small(f, p + ".have", none.data(), none.size()) != 0)
        return -1;
    if (put_small(f, p, "", 0) != 0)
        return -1;
    return write_size(f, p + ".size", size); /* last: until it is there, there is no download */
}

int puddle_files_fetch_put(puddle_files *f, const char *id, uint32_t n, const unsigned char *data, size_t len)
{
    if (!puddle_file_id_valid(id))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = at(f, f->partial, id);
    int64_t size = read_size(f, p + ".size");
    if (size <= 0)
        return 1;
    uint32_t count = puddle_file_chunk_count(size);
    if (n >= count || len != puddle_file_chunk_len(size, n))
        return -1;
    std::string list = slurp(f, p + ".chunks", (size_t)count * 32);
    std::string map = slurp(f, p + ".have", count);
    if (list.size() != (size_t)count * 32 || map.size() != count)
        return -2;
    unsigned char h[32];
    puddle_sha256(data, len, h);
    if (memcmp(h, list.data() + (size_t)n * 32, 32) != 0)
        return -1;
    if (map[n] == 1)
        return 0;
    if (write_at(f, p, (int64_t)n * PUDDLE_FILE_CHUNK, data, len) != 0)
        return -2;
    map[n] = 1;
    return put_small(f, p + ".have", map.data(), map.size()) == 0 ? 0 : -2;
}

int64_t puddle_files_fetch_next(puddle_files *f, const char *id)
{
    if (!puddle_file_id_valid(id))
        return -1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = at(f, f->partial, id);
    int64_t size = read_size(f, p + ".size");
    if (size <= 0)
        return -1;
    std::string map = slurp(f, p + ".have", puddle_file_chunk_count(size));
    for (size_t i = 0; i < map.size(); i++)
        if (map[i] != 1)
            return (int64_t)i;
    return map.size() == puddle_file_chunk_count(size) ? -1 : 0;
}

int puddle_files_fetch_finish(puddle_files *f, const char *id)
{
    if (!puddle_file_id_valid(id))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = at(f, f->partial, id), w = at(f, f->dir, id);
    int64_t size = read_size(f, p + ".size");
    if (size <= 0)
        return 1;
    std::string map = slurp(f, p + ".have", puddle_file_chunk_count(size));
    if (map.size() != puddle_file_chunk_count(size) || map.find('\0') != std::string::npos)
        return 1;
    if (is_blob(f, w)) { /* here whole already, by another way */
        for (const char *x : { "", ".chunks", ".have", ".size" })
            remove_blob(f, p + x);
        return 0;
    }
    remove_blob(f, w + ".chunks"); /* left by a finish cut short */
    if (puddle_blob_move(f->st, (p + ".chunks").c_str(), (w + ".chunks").c_str()) != 0 ||
        puddle_blob_move(f->st, p.c_str(), w.c_str()) != 0)
        return -1;
    remove_blob(f, p + ".have");
    remove_blob(f, p + ".size");
    return 0;
}

/* ---------------------------------------------------------------- uploads */

static void drop_upload_locked(puddle_files *f, const std::string &token);

int puddle_files_upload_create(puddle_files *f, int64_t size, char token[PUDDLE_UPLOAD_TOKEN_LEN + 1])
{
    if (size <= 0 || size > PUDDLE_FILE_HARD_MAX)
        return -1;
    unsigned char raw[PUDDLE_UPLOAD_TOKEN_LEN / 2];
    if (RAND_bytes(raw, sizeof raw) != 1)
        return -1;
    puddle_hex_encode(raw, sizeof raw, token);
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = f->uploads + "/" + token;
    std::string none((size_t)puddle_file_chunk_count(size), '\0');
    if (put_small(f, p, "", 0) != 0)
        return -1;
    if (put_small(f, p + ".have", none.data(), none.size()) != 0 || write_size(f, p + ".size", size) != 0)
        return -1;
    f->touched[token] = 0;
    return 0;
}

int puddle_files_upload_adopt(puddle_files *f, int src, int64_t max_size, char token[PUDDLE_UPLOAD_TOKEN_LEN + 1], int *cloned)
{
    int64_t size = puddle_fd_size(src);
    if (size < 0)
        return -1;
    if (max_size <= 0 || max_size > PUDDLE_FILE_HARD_MAX)
        max_size = PUDDLE_FILE_HARD_MAX;
    if (size == 0 || size > max_size)
        return -2;
    unsigned char raw[PUDDLE_UPLOAD_TOKEN_LEN / 2];
    if (RAND_bytes(raw, sizeof raw) != 1)
        return -1;
    puddle_hex_encode(raw, sizeof raw, token);
    std::string p = f->uploads + "/" + token;
    int how = 0; /* outside the lock: a copy of a big file takes a while */
    if (puddle_blob_put_fd(f->st, p.c_str(), src, &how) != 0)
        return -1;
    if (puddle_blob_size(f->st, p.c_str()) != size) { /* it changed while being copied: send nothing rather than half of each */
        remove_blob(f, p);
        return -1;
    }
    std::lock_guard<std::mutex> hold(f->mu);
    std::string all((size_t)puddle_file_chunk_count(size), '\1');
    if (put_small(f, p + ".have", all.data(), all.size()) != 0 || write_size(f, p + ".size", size) != 0) {
        drop_upload_locked(f, token);
        return -1;
    }
    f->touched[token] = 0;
    if (cloned)
        *cloned = how;
    return 0;
}

int puddle_files_upload_put(puddle_files *f, const char *token, uint32_t n, const unsigned char *data, size_t len)
{
    if (!puddle_upload_token_valid(token))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = f->uploads + "/" + token;
    int64_t size = read_size(f, p + ".size");
    if (size <= 0)
        return 1;
    uint32_t count = puddle_file_chunk_count(size);
    if (n >= count || len != puddle_file_chunk_len(size, n))
        return -1;
    std::string map = slurp(f, p + ".have", count);
    if (map.size() != count || write_at(f, p, (int64_t)n * PUDDLE_FILE_CHUNK, data, len) != 0)
        return -2;
    map[n] = 1;
    f->touched[token] = 0; /* counted again from the next expiry pass */
    return put_small(f, p + ".have", map.data(), map.size()) == 0 ? 0 : -2;
}

int puddle_files_upload_info(puddle_files *f, const char *token, int64_t *size, uint32_t *have, uint32_t *count)
{
    if (!puddle_upload_token_valid(token))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = f->uploads + "/" + token;
    int64_t sz = read_size(f, p + ".size");
    if (sz <= 0)
        return 1;
    std::string map = slurp(f, p + ".have", puddle_file_chunk_count(sz));
    uint32_t got = 0;
    for (char c : map)
        got += c == 1;
    *size = sz;
    *have = got;
    *count = puddle_file_chunk_count(sz);
    return 0;
}

static void drop_upload_locked(puddle_files *f, const std::string &token)
{
    std::string p = f->uploads + "/" + token;
    for (const std::string &x : { p, p + ".have", p + ".size", p + ".chunks" })
        remove_blob(f, x);
    f->touched.erase(token);
}

int puddle_files_upload_finish(puddle_files *f, const char *token, char id[PUDDLE_FILE_ID_LEN + 1])
{
    if (!puddle_upload_token_valid(token))
        return 1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::string p = f->uploads + "/" + token;
    int64_t size = read_size(f, p + ".size");
    if (size <= 0)
        return 1;
    uint32_t count = puddle_file_chunk_count(size);
    std::string map = slurp(f, p + ".have", count);
    if (map.size() != count || map.find('\0') != std::string::npos)
        return 2;
    /* hash each chunk as it is: the file's id comes from what is on disk, not from anything the owner said */
    std::vector<unsigned char> hashes((size_t)count * 32);
    unsigned char *buf = (unsigned char *)malloc(PUDDLE_FILE_CHUNK);
    int bad = !buf;
    for (uint32_t i = 0; !bad && i < count; i++) {
        size_t len = puddle_file_chunk_len(size, i);
        bad = puddle_blob_read_at(f->st, p.c_str(), (int64_t)i * PUDDLE_FILE_CHUNK, len, buf) != 0;
        if (!bad)
            puddle_sha256(buf, len, &hashes[(size_t)i * 32]);
    }
    free(buf);
    if (bad)
        return -1;
    id_of(hashes.data(), count, id);
    std::string w = at(f, f->dir, id);
    if (!is_blob(f, w)) { /* the same bytes may be here already, sent or received before */
        if (listed(f, id) != 0)
            return -1;
        if (put_small(f, w + ".chunks", hashes.data(), hashes.size()) != 0 || puddle_blob_move(f->st, p.c_str(), w.c_str()) != 0)
            return -1;
    }
    drop_upload_locked(f, token);
    return 0;
}

int puddle_files_upload_cancel(puddle_files *f, const char *token)
{
    if (!puddle_upload_token_valid(token))
        return 0;
    std::lock_guard<std::mutex> hold(f->mu);
    drop_upload_locked(f, token);
    return 0;
}

int puddle_files_upload_expire(puddle_files *f, int64_t now_ms, int64_t max_age_ms)
{
    std::lock_guard<std::mutex> hold(f->mu);
    std::vector<std::string> old;
    for (auto &t : f->touched) {
        if (t.second == 0)
            t.second = now_ms; /* first seen by this pass: its time starts now */
        else if (now_ms - t.second > max_age_ms)
            old.push_back(t.first);
    }
    for (const auto &t : old)
        drop_upload_locked(f, t);
    return (int)old.size();
}

/* ---------------------------------------------------------------- notes */

static std::vector<std::string> read_notes(puddle_files *f, const char *id)
{
    std::vector<std::string> out;
    std::string text = slurp(f, at(f, f->notes, id), 1 << 20), line;
    for (char ch : text) {
        if (ch == '\n') {
            if (!line.empty())
                out.push_back(line);
            line.clear();
        } else {
            line += ch;
        }
    }
    if (!line.empty())
        out.push_back(line);
    return out;
}

static int write_notes(puddle_files *f, const char *id, const std::vector<std::string> &lines)
{
    std::string p = at(f, f->notes, id);
    if (lines.empty())
        return puddle_blob_remove(f->st, p.c_str());
    std::string text;
    for (const auto &l : lines)
        text += l + "\n";
    return put_small(f, p, text.data(), text.size());
}

int puddle_files_note_add(puddle_files *f, const char *id, const char *line)
{
    if (!puddle_file_id_valid(id) || !line || !*line || strlen(line) > 400 || strchr(line, '\n'))
        return -1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::vector<std::string> lines = read_notes(f, id);
    for (const auto &l : lines)
        if (l == line)
            return 0;
    if (lines.size() >= 2000) /* a note per peer and message; this many is someone flooding us */
        return -1;
    lines.push_back(line);
    return write_notes(f, id, lines);
}

void puddle_files_note_each(puddle_files *f, const char *id, const char *prefix, int (*fn)(void *user, const char *line), void *user)
{
    if (!puddle_file_id_valid(id))
        return;
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> hold(f->mu);
        lines = read_notes(f, id);
    }
    size_t n = strlen(prefix);
    for (const auto &l : lines)
        if (!l.compare(0, n, prefix) && fn(user, l.c_str()))
            return;
}

int puddle_files_note_remove(puddle_files *f, const char *id, const char *prefix)
{
    if (!puddle_file_id_valid(id))
        return -1;
    std::lock_guard<std::mutex> hold(f->mu);
    std::vector<std::string> lines = read_notes(f, id), kept;
    size_t n = strlen(prefix);
    for (const auto &l : lines)
        if (l.compare(0, n, prefix))
            kept.push_back(l);
    if (kept.size() == lines.size())
        return 0;
    return write_notes(f, id, kept) == 0 ? (int)(lines.size() - kept.size()) : -1;
}

/* ---------------------------------------------------------------- which messages carry it */

namespace {
struct Refs {
    int64_t made = 0;
    std::vector<std::string> lines; /* "<chat> <message>" */
};
} // namespace

static Refs read_refs(puddle_files *f, const char *id)
{
    Refs r;
    std::string text = slurp(f, at(f, f->refs, id), 1 << 20);
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        if (line.compare(0, 5, "made ") == 0)
            r.made = strtoll(line.c_str() + 5, NULL, 10);
        else if (!line.empty())
            r.lines.push_back(line);
    }
    return r;
}

static int write_refs(puddle_files *f, const char *id, const Refs &r)
{
    std::string text = "made " + std::to_string(r.made) + "\n";
    for (const auto &l : r.lines)
        text += l + "\n";
    return put_small(f, at(f, f->refs, id), text.data(), text.size());
}

int puddle_files_ref(puddle_files *f, const char *id, const char *chat, const char *message, int64_t now_ms)
{
    if (!puddle_file_id_valid(id) || !chat || !message || strchr(chat, ' ') || strchr(chat, '\n') || strchr(message, '\n'))
        return -1;
    std::lock_guard<std::mutex> hold(f->mu);
    Refs r = read_refs(f, id);
    std::string line = std::string(chat) + " " + message;
    for (const auto &l : r.lines)
        if (l == line)
            return 0;
    if (!r.made)
        r.made = now_ms;
    r.lines.push_back(line);
    return write_refs(f, id, r);
}

int puddle_files_unref(puddle_files *f, const char *id, const char *chat, const char *message)
{
    if (!puddle_file_id_valid(id))
        return -1;
    std::lock_guard<std::mutex> hold(f->mu);
    Refs r = read_refs(f, id);
    std::string line = std::string(chat) + " " + message;
    for (size_t i = 0; i < r.lines.size(); i++)
        if (r.lines[i] == line) {
            r.lines.erase(r.lines.begin() + (long)i);
            if (r.lines.empty())
                return puddle_blob_remove(f->st, at(f, f->refs, id).c_str()) == 0 ? 0 : -1;
            if (write_refs(f, id, r) != 0)
                return -1;
            break;
        }
    return (int)r.lines.size();
}

int puddle_files_ref_count(puddle_files *f, const char *id)
{
    if (!puddle_file_id_valid(id))
        return 0;
    std::lock_guard<std::mutex> hold(f->mu);
    return (int)read_refs(f, id).lines.size();
}

struct sweep_list {
    std::vector<std::string> ids;
};

static int collect(void *user, const char *id, puddle_file_state)
{
    ((sweep_list *)user)->ids.push_back(id);
    return 0;
}

int puddle_files_sweep(puddle_files *f, int64_t now_ms, int64_t grace_ms, void (*gone)(void *user, const char *id), void *user)
{
    sweep_list all;
    puddle_files_each(f, collect, &all);
    int removed = 0;
    for (const auto &id : all.ids) {
        bool drop = false;
        {
            std::lock_guard<std::mutex> hold(f->mu);
            Refs r = read_refs(f, id.c_str());
            if (r.lines.empty()) {
                if (!r.made) { /* not seen before (kept before refs were): its day starts now */
                    r.made = now_ms;
                    write_refs(f, id.c_str(), r);
                } else {
                    drop = now_ms - r.made > grace_ms;
                }
            }
        }
        if (drop && puddle_files_remove(f, id.c_str()) == 0) {
            remove_blob(f, at(f, f->refs, id));
            removed++;
            if (gone)
                gone(user, id.c_str());
        }
    }
    return removed;
}

struct usage_sum {
    puddle_files *f;
    int64_t count, bytes;
};

static int add_usage(void *user, const char *id, puddle_file_state)
{
    usage_sum *u = (usage_sum *)user;
    int64_t have = 0;
    if (puddle_files_state(u->f, id, NULL, &have) != PUDDLE_FILE_ABSENT) {
        u->count++;
        u->bytes += have;
    }
    return 0;
}

void puddle_files_usage(puddle_files *f, int64_t *count, int64_t *bytes)
{
    usage_sum u = { f, 0, 0 };
    puddle_files_each(f, add_usage, &u);
    *count = u.count;
    *bytes = u.bytes;
}

/* ---------------------------------------------------------------- from before format version 3 */

namespace {
struct LegacyName {
    std::string folder, id, suffix;
};

/* every blob in files/ named by an id ("<id>", "<id>.chunks", ...) */
std::vector<LegacyName> legacy_names(puddle_storage *st)
{
    std::vector<LegacyName> out;
    for (const char *folder : { "files", "files/partial", "files/refs", "files/notes" }) {
        std::vector<std::pair<std::string, bool>> names;
        puddle_blob_list(
            st, folder,
            [](void *u, const char *name, int is_folder) {
                ((std::vector<std::pair<std::string, bool>> *)u)->emplace_back(name, is_folder != 0);
                return 0;
            },
            &names);
        for (const auto &[name, is_folder] : names) {
            if (is_folder || name.size() < PUDDLE_FILE_ID_LEN)
                continue;
            std::string id = name.substr(0, PUDDLE_FILE_ID_LEN), suffix = name.substr(PUDDLE_FILE_ID_LEN);
            if (puddle_file_id_valid(id.c_str()) && (suffix.empty() || suffix == ".chunks" || suffix == ".have" || suffix == ".size"))
                out.push_back({ folder, id, suffix });
        }
    }
    return out;
}
} // namespace

int puddle_files_legacy_count(puddle_storage *st)
{
    return (int)legacy_names(st).size();
}

int puddle_files_move_legacy(puddle_storage *st, int (*step)(void *ctx), void *ctx)
{
    if (!puddle_storage_keyed(st))
        return -1;
    for (const LegacyName &n : legacy_names(st)) {
        char tag[PUDDLE_TAG_LEN + 1];
        if (puddle_storage_tag(st, "file", n.id.c_str(), tag) != 0)
            return -1;
        std::string from = n.folder + "/" + n.id + n.suffix, to = n.folder + "/" + tag + n.suffix;
        if ((n.folder == "files" || n.folder == "files/partial") && puddle_record_put(st, LIST, n.id.c_str(), "", 0) != 0)
            return -1;
        if (puddle_blob_exists(st, to.c_str()) == 1) { /* written by its tag since: that one is the newer */
            if (puddle_blob_remove(st, from.c_str()) != 0)
                return -1;
        } else if (puddle_blob_move(st, from.c_str(), to.c_str()) != 0) {
            return -1;
        }
        if (step && step(ctx))
            return 1;
    }
    return 0;
}
