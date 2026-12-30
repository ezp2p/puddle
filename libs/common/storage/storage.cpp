/* storage/storage.h: the interface, and its two drivers. A driver keeps blobs; records and secrets are blobs at fixed
 * paths, so both drivers lay them out the same way. */
#include "storage/storage.h"

#include "base/history.h"
#include "base/log.h"
#include "platform/clock.h"
#include "platform/fsutil.h"

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <errno.h>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

struct puddle_reader {
    virtual ~puddle_reader() = default;
    virtual int64_t size() const = 0;
    virtual int64_t read(int64_t offset, void *buf, size_t len) = 0;
};

struct puddle_blob_writer {
    virtual ~puddle_blob_writer() = default;
    virtual int write(const void *data, size_t len) = 0;
    virtual int commit() = 0; /* once */
};

/* What every driver does. The C functions below check names and paths, and hand over to it. */
struct puddle_storage {
    virtual ~puddle_storage() = default;
    virtual int put(const std::string &path, const void *data, size_t len) = 0;
    virtual int get(const std::string &path, size_t max, char **data, size_t *len) = 0;
    virtual int append(const std::string &path, const void *data, size_t len) = 0;
    virtual int exists(const std::string &path) = 0;
    virtual int remove(const std::string &path) = 0;
    virtual int removeAll(const std::string &path) = 0;
    virtual int move(const std::string &from, const std::string &to) = 0;
    virtual int list(const std::string &path, std::vector<std::pair<std::string, bool>> &out) = 0;
    virtual puddle_reader *open(const std::string &path) = 0;
    virtual puddle_blob_writer *create(const std::string &path) = 0;
    /* bytes at `offset` of the blob (made if missing; a gap before them reads as zeros) */
    virtual int writeAt(const std::string &path, int64_t offset, const void *data, size_t len) = 0;
    /* cut the blob to `len` bytes, flushed */
    virtual int truncate(const std::string &path, int64_t len) = 0;
    /* a new blob at `path` (which must not exist), a copy of the open file `fd` from its start: 1 cloned, 0 copied, -1 */
    virtual int adopt(const std::string &path, int fd) = 0;
    /* leftover temporary files to the trash (puddle_storage_trash_leftovers); none by default */
    virtual int trashLeftovers(int64_t cutoff_ms, puddle_trash_report &r)
    {
        (void)cutoff_ms;
        (void)r;
        return 0;
    }

    /* the history key, once given (puddle_storage_set_history_key) */
    unsigned char hk[PUDDLE_HISTORY_KEY_LEN] = { 0 };
    bool keyed = false;

    /* puddle_storage_attach */
    struct Attached {
        std::string slot;
        void *obj;
        void (*free_fn)(void *);
    };
    std::mutex attach_mu;
    std::vector<Attached> attached;
};

namespace {

constexpr size_t kGetMax = (size_t)64 * 1024 * 1024;
constexpr size_t kPathMax = 512;

bool name_ok(const char *s, size_t n)
{
    if (n == 0 || n > 128 || s[0] == '.')
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return false;
    }
    return true;
}

bool name_ok(const char *s)
{
    return s && name_ok(s, strlen(s));
}

/* names joined by '/'; "" only where `empty_ok` (the top of the data folder) */
bool path_ok(const char *p, bool empty_ok = false)
{
    if (!p)
        return false;
    size_t n = strlen(p);
    if (n == 0)
        return empty_ok;
    if (n > kPathMax)
        return false;
    size_t start = 0;
    for (size_t i = 0; i <= n; i++)
        if (i == n || p[i] == '/') {
            if (!name_ok(p + start, i - start))
                return false;
            start = i + 1;
        }
    return true;
}

char *copy_out(const char *data, size_t len)
{
    char *out = (char *)malloc(len + 1);
    if (out) {
        memcpy(out, data, len);
        out[len] = '\0';
    }
    return out;
}

std::string record_folder(const char *collection)
{
    return !strcmp(collection, "state") ? std::string("state") : std::string("state/") + collection;
}

std::string record_path(const char *collection, const char *key)
{
    return !strcmp(collection, "state") ? std::string("state/") + key : std::string("state/") + collection + "/" + key + ".json";
}

std::string parent_of(const std::string &path)
{
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

/* ---- readers ---- */

class FdReader final : public puddle_reader {
public:
    FdReader(int fd, int64_t size) : fd_(fd), size_(size) {}
    ~FdReader() override { puddle_fd_close(fd_); }
    int64_t size() const override { return size_; }
    int64_t read(int64_t offset, void *buf, size_t len) override
    {
        if (offset < 0)
            return -1;
        if (offset >= size_)
            return 0;
        std::lock_guard<std::mutex> hold(mu_);
        if (puddle_fd_seek(fd_, offset) != offset)
            return -1;
        if ((int64_t)len > size_ - offset)
            len = (size_t)(size_ - offset);
        size_t got = 0;
        while (got < len) {
            int64_t r = puddle_fd_read(fd_, (char *)buf + got, len - got);
            if (r < 0)
                return -1;
            if (r == 0)
                break;
            got += (size_t)r;
        }
        return (int64_t)got;
    }

private:
    std::mutex mu_;
    int fd_;
    int64_t size_;
};

class BytesReader final : public puddle_reader {
public:
    explicit BytesReader(std::string bytes) : bytes_(std::move(bytes)) {}
    int64_t size() const override { return (int64_t)bytes_.size(); }
    int64_t read(int64_t offset, void *buf, size_t len) override
    {
        if (offset < 0)
            return -1;
        if ((uint64_t)offset >= bytes_.size())
            return 0;
        size_t n = bytes_.size() - (size_t)offset;
        if (n > len)
            n = len;
        memcpy(buf, bytes_.data() + offset, n);
        return (int64_t)n;
    }

private:
    std::string bytes_;
};

/* ---- files ---- */

/* A temporary file beside where the blob goes ('.'-named, so no listing shows it), renamed over it on commit. */
class FileWriter final : public puddle_blob_writer {
public:
    FileWriter(int fd, std::string tmp, std::string final, std::string dir)
        : fd_(fd), tmp_(std::move(tmp)), final_(std::move(final)), dir_(std::move(dir)) {}
    ~FileWriter() override
    {
        if (fd_ >= 0) { /* not committed */
            puddle_fd_close(fd_);
            puddle_remove_file(tmp_.c_str());
        }
    }
    int write(const void *data, size_t len) override { return fd_ >= 0 ? puddle_fd_write_all(fd_, data, len) : -1; }
    int commit() override
    {
        int rc = puddle_fsync_fd(fd_);
        puddle_fd_close(fd_);
        fd_ = -1;
        if (rc == 0)
            rc = puddle_rename(tmp_.c_str(), final_.c_str());
        if (rc != 0) {
            puddle_remove_file(tmp_.c_str());
            return -1;
        }
        puddle_fsync_dir(dir_.c_str());
        return 0;
    }

private:
    int fd_;
    std::string tmp_, final_, dir_;
};

class Files final : public puddle_storage {
public:
    explicit Files(std::string dataDir) : root_(std::move(dataDir)) {}

    int put(const std::string &path, const void *data, size_t len) override
    {
        std::string dir = full(parent_of(path));
        if (puddle_mkdir_p(dir.c_str()) != 0)
            return -1;
        /* owner-only either way: puddle_write_file_atomic creates every file so */
        return puddle_write_file_atomic(dir.c_str(), full(path).c_str(), data, len);
    }

    int get(const std::string &path, size_t max, char **data, size_t *len) override
    {
        *data = NULL;
        *len = 0;
        int fd = puddle_fd_open(full(path).c_str(), PUDDLE_F_READ);
        if (fd < 0)
            return errno == ENOENT || errno == ENOTDIR ? 1 : -1;
        int64_t size = puddle_fd_size(fd);
        if (size < 0 || (uint64_t)size > max) {
            puddle_fd_close(fd);
            errno = size < 0 ? EISDIR : EFBIG;
            return -1;
        }
        char *buf = (char *)malloc((size_t)size + 1);
        size_t got = 0;
        while (buf && got < (size_t)size) {
            int64_t r = puddle_fd_read(fd, buf + got, (size_t)size - got);
            if (r <= 0)
                break;
            got += (size_t)r;
        }
        puddle_fd_close(fd);
        if (!buf)
            return -1;
        buf[got] = '\0';
        *data = buf;
        *len = got;
        return 0;
    }

    int append(const std::string &path, const void *data, size_t len) override
    {
        std::string dir = full(parent_of(path));
        if (puddle_mkdir_p(dir.c_str()) != 0)
            return -1;
        int fd = puddle_fd_open(full(path).c_str(), PUDDLE_F_WRITE | PUDDLE_F_APPEND | PUDDLE_F_CREATE);
        if (fd < 0)
            return -1;
        int64_t before = puddle_fd_end(fd);
        if (puddle_fd_write_all(fd, data, len) != 0) {
            int saved = errno;
            if (before >= 0 && puddle_fd_truncate(fd, before) != 0) {} /* don't leave half a record behind */
            puddle_fd_close(fd);
            errno = saved;
            return -1;
        }
        int rc = puddle_fsync_fd(fd);
        puddle_fd_close(fd);
        if (rc == 0)
            puddle_fsync_dir(dir.c_str());
        return rc;
    }

    int exists(const std::string &path) override
    {
        std::string f = full(path);
        return puddle_path_is_file(f.c_str()) ? 1 : puddle_path_is_dir(f.c_str()) ? 2 : 0;
    }

    int remove(const std::string &path) override
    {
        std::string f = full(path);
        bool was = puddle_path_exists(f.c_str());
        if (puddle_remove_file(f.c_str()) != 0)
            return -1;
        if (was)
            puddle_fsync_dir(full(parent_of(path)).c_str()); /* gone for good, even after a crash */
        return 0;
    }

    int removeAll(const std::string &path) override
    {
        int rc = removeTree(full(path));
        puddle_fsync_dir(full(parent_of(path)).c_str());
        return rc;
    }

    int move(const std::string &from, const std::string &to) override
    {
        std::string t = full(to);
        if (puddle_path_exists(t.c_str())) {
            errno = EEXIST;
            return -1;
        }
        std::string dir = full(parent_of(to));
        if (puddle_mkdir_p(dir.c_str()) != 0 || puddle_rename(full(from).c_str(), t.c_str()) != 0)
            return -1;
        puddle_fsync_dir(dir.c_str());
        std::string fromDir = full(parent_of(from));
        if (fromDir != dir)
            puddle_fsync_dir(fromDir.c_str());
        return 0;
    }

    int list(const std::string &path, std::vector<std::pair<std::string, bool>> &out) override
    {
        std::string dir = full(path);
        puddle_dir *d = puddle_dir_open(dir.c_str());
        if (!d)
            return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
        for (const char *name; (name = puddle_dir_next(d));) {
            if (!name_ok(name))
                continue; /* temp files (".tmp-..."), and anything no path could name */
            out.emplace_back(name, puddle_path_is_dir((dir + "/" + name).c_str()) != 0);
        }
        puddle_dir_close(d);
        return 0;
    }

    puddle_reader *open(const std::string &path) override
    {
        int fd = puddle_fd_open(full(path).c_str(), PUDDLE_F_READ);
        if (fd < 0)
            return NULL;
        int64_t size = puddle_fd_size(fd);
        if (size < 0) {
            puddle_fd_close(fd);
            errno = ENOENT; /* a folder: no blob there */
            return NULL;
        }
        puddle_reader *r = new (std::nothrow) FdReader(fd, size);
        if (!r)
            puddle_fd_close(fd);
        return r;
    }

    puddle_blob_writer *create(const std::string &path) override
    {
        std::string dir = full(parent_of(path));
        if (puddle_mkdir_p(dir.c_str()) != 0)
            return NULL;
        static std::atomic<unsigned> seq{ 0 };
        for (int tries = 0; tries < 8; tries++) {
            char name[64];
            snprintf(name, sizeof name, "/.tmp-blob-%u-%u", (unsigned)(uintptr_t)this & 0xffffu, seq.fetch_add(1));
            std::string tmp = dir + name;
            int fd = puddle_fd_open(tmp.c_str(), PUDDLE_F_WRITE | PUDDLE_F_CREATE | PUDDLE_F_EXCL);
            if (fd >= 0) {
                puddle_blob_writer *w = new (std::nothrow) FileWriter(fd, tmp, full(path), dir);
                if (!w) {
                    puddle_fd_close(fd);
                    puddle_remove_file(tmp.c_str());
                }
                return w;
            }
            if (errno != EEXIST)
                return NULL;
        }
        return NULL;
    }

    int writeAt(const std::string &path, int64_t offset, const void *data, size_t len) override
    {
        std::string dir = full(parent_of(path));
        if (puddle_mkdir_p(dir.c_str()) != 0)
            return -1;
        int fd = puddle_fd_open(full(path).c_str(), PUDDLE_F_WRITE | PUDDLE_F_CREATE);
        if (fd < 0)
            return -1;
        int rc = puddle_fd_seek(fd, offset) == offset && puddle_fd_write_all(fd, data, len) == 0 ? 0 : -1;
        puddle_fd_close(fd);
        return rc;
    }

    int truncate(const std::string &path, int64_t len) override
    {
        int fd = puddle_fd_open(full(path).c_str(), PUDDLE_F_WRITE);
        if (fd < 0)
            return -1;
        int rc = puddle_fd_truncate(fd, len) == 0 && puddle_fsync_fd(fd) == 0 ? 0 : -1;
        puddle_fd_close(fd);
        return rc;
    }

    int adopt(const std::string &path, int fd) override
    {
        std::string dir = full(parent_of(path));
        if (puddle_mkdir_p(dir.c_str()) != 0)
            return -1;
        return puddle_fd_clone_to(fd, full(path).c_str());
    }

    int trashLeftovers(int64_t cutoff_ms, puddle_trash_report &r) override
    {
        std::string trash = full(PUDDLE_TRASH_DIR);
        std::vector<std::pair<std::string, int64_t>> in_trash; /* names and sizes */
        if (puddle_dir *d = puddle_dir_open(trash.c_str())) {
            for (const char *name; (name = puddle_dir_next(d));) {
                int64_t sz = puddle_path_size((trash + "/" + name).c_str());
                if (sz >= 0)
                    in_trash.emplace_back(name, sz);
            }
            puddle_dir_close(d);
        }
        int rc = 0;
        std::vector<std::string> found;
        leftovers(root_, "", cutoff_ms, found);
        for (const std::string &rel : found) {
            std::string from = full(rel);
            int64_t size = puddle_path_size(from.c_str());
            if (size < 0)
                continue;
            bool dup = false;
            for (const auto &[name, sz] : in_trash)
                if (sz == size && sameBytes(from, trash + "/" + name)) {
                    dup = true;
                    break;
                }
            if (dup) {
                if (puddle_remove_file(from.c_str()) != 0) {
                    rc = -1;
                    continue;
                }
                puddle_fsync_dir(full(parent_of(rel)).c_str());
                r.duplicates++;
                continue;
            }
            std::string name; /* where it was, in one name: "chats/x/.tmp-blob-1-2" is "chats--x--tmp-blob-1-2" */
            for (size_t i = 0; i < rel.size(); i++) {
                if (rel[i] == '/')
                    name += "--";
                else if (!(rel[i] == '.' && (i == 0 || rel[i - 1] == '/')))
                    name += rel[i];
            }
            std::string to = name;
            for (int n = 2; puddle_path_exists((trash + "/" + to).c_str()); n++)
                to = name + "-" + std::to_string(n);
            if (puddle_mkdir_p(trash.c_str()) != 0 || puddle_rename(from.c_str(), (trash + "/" + to).c_str()) != 0) {
                rc = -1;
                continue;
            }
            puddle_fsync_dir(trash.c_str());
            puddle_fsync_dir(full(parent_of(rel)).c_str());
            in_trash.emplace_back(to, size);
            r.moved++;
            r.moved_bytes += (uint64_t)size;
        }
        for (const auto &[name, sz] : in_trash) {
            r.files++;
            r.bytes += (uint64_t)sz;
        }
        return rc;
    }

private:
    std::string full(const std::string &path) const { return path.empty() ? root_ : root_ + "/" + path; }

    /* every temporary file under `dir` (`rel` in the data folder) last changed before `cutoff_ms`; not in the trash */
    static void leftovers(const std::string &dir, const std::string &rel, int64_t cutoff_ms, std::vector<std::string> &out)
    {
        puddle_dir *d = puddle_dir_open(dir.c_str());
        if (!d)
            return;
        std::vector<std::string> names;
        for (const char *name; (name = puddle_dir_next(d));)
            names.push_back(name);
        puddle_dir_close(d);
        for (const std::string &n : names) {
            std::string p = dir + "/" + n, r = rel.empty() ? n : rel + "/" + n;
            if (puddle_path_is_dir(p.c_str())) {
                if (!(rel.empty() && n == PUDDLE_TRASH_DIR))
                    leftovers(p, r, cutoff_ms, out);
            } else if (n.compare(0, 5, ".tmp-") == 0) {
                int64_t m = puddle_path_mtime_ms(p.c_str());
                if (m >= 0 && m < cutoff_ms)
                    out.push_back(r);
            }
        }
    }

    static bool sameBytes(const std::string &a, const std::string &b)
    {
        int fa = puddle_fd_open(a.c_str(), PUDDLE_F_READ), fb = puddle_fd_open(b.c_str(), PUDDLE_F_READ);
        bool same = fa >= 0 && fb >= 0;
        std::vector<char> x(64 * 1024), y(64 * 1024);
        while (same) {
            int64_t n = puddle_fd_read(fa, x.data(), x.size()), m = puddle_fd_read(fb, y.data(), y.size());
            if (n != m || n < 0 || memcmp(x.data(), y.data(), (size_t)(n > 0 ? n : 0)) != 0)
                same = false;
            else if (n == 0)
                break;
        }
        if (fa >= 0)
            puddle_fd_close(fa);
        if (fb >= 0)
            puddle_fd_close(fb);
        return same;
    }

    static int removeTree(const std::string &dir)
    {
        if (puddle_path_is_file(dir.c_str()))
            return puddle_remove_file(dir.c_str());
        puddle_dir *d = puddle_dir_open(dir.c_str());
        if (!d)
            return errno == ENOENT ? 0 : -1;
        std::vector<std::string> names;
        for (const char *name; (name = puddle_dir_next(d));)
            names.push_back(name);
        puddle_dir_close(d);
        int rc = 0;
        for (const auto &n : names) {
            std::string p = dir + "/" + n;
            if (puddle_path_is_dir(p.c_str()) ? removeTree(p) != 0 : puddle_remove_file(p.c_str()) != 0)
                rc = -1;
        }
        if (puddle_remove_dir(dir.c_str()) != 0 && errno != ENOENT)
            rc = -1;
        return rc;
    }

    std::string root_;
};

/* ---- memory ---- */

class Memory final : public puddle_storage {
public:
    int put(const std::string &path, const void *data, size_t len) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        if (isFolder(path)) {
            errno = EISDIR;
            return -1;
        }
        blobs_[path] = std::string((const char *)data, len);
        return 0;
    }

    int get(const std::string &path, size_t max, char **data, size_t *len) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        *data = NULL;
        *len = 0;
        auto b = blobs_.find(path);
        if (b == blobs_.end())
            return 1;
        if (b->second.size() > max) {
            errno = EFBIG;
            return -1;
        }
        *data = copy_out(b->second.data(), b->second.size());
        *len = b->second.size();
        return *data ? 0 : -1;
    }

    int append(const std::string &path, const void *data, size_t len) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        if (isFolder(path)) {
            errno = EISDIR;
            return -1;
        }
        blobs_[path].append((const char *)data, len);
        return 0;
    }

    int exists(const std::string &path) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        return blobs_.count(path) ? 1 : isFolder(path) ? 2 : 0;
    }

    int remove(const std::string &path) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        blobs_.erase(path);
        return 0;
    }

    int removeAll(const std::string &path) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        blobs_.erase(path);
        std::string prefix = path + "/";
        for (auto it = blobs_.lower_bound(prefix); it != blobs_.end() && it->first.compare(0, prefix.size(), prefix) == 0;)
            it = blobs_.erase(it);
        return 0;
    }

    int move(const std::string &from, const std::string &to) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        if (blobs_.count(to) || isFolder(to)) {
            errno = EEXIST;
            return -1;
        }
        auto b = blobs_.find(from);
        if (b != blobs_.end()) {
            blobs_[to] = std::move(b->second);
            blobs_.erase(b);
            return 0;
        }
        std::string prefix = from + "/";
        std::vector<std::pair<std::string, std::string>> moved;
        for (auto it = blobs_.lower_bound(prefix); it != blobs_.end() && it->first.compare(0, prefix.size(), prefix) == 0;) {
            moved.emplace_back(to + "/" + it->first.substr(prefix.size()), std::move(it->second));
            it = blobs_.erase(it);
        }
        if (moved.empty()) {
            errno = ENOENT;
            return -1;
        }
        for (auto &m : moved)
            blobs_[m.first] = std::move(m.second);
        return 0;
    }

    int list(const std::string &path, std::vector<std::pair<std::string, bool>> &out) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        std::string prefix = path.empty() ? std::string() : path + "/";
        std::set<std::string> folders;
        for (auto it = blobs_.lower_bound(prefix); it != blobs_.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it) {
            std::string rest = it->first.substr(prefix.size());
            size_t slash = rest.find('/');
            if (slash == std::string::npos)
                out.emplace_back(rest, false);
            else if (folders.insert(rest.substr(0, slash)).second)
                out.emplace_back(rest.substr(0, slash), true);
        }
        return 0;
    }

    puddle_reader *open(const std::string &path) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        auto b = blobs_.find(path);
        if (b == blobs_.end()) {
            errno = ENOENT;
            return NULL;
        }
        return new (std::nothrow) BytesReader(b->second);
    }

    puddle_blob_writer *create(const std::string &path) override;

    int writeAt(const std::string &path, int64_t offset, const void *data, size_t len) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        if (isFolder(path) || offset < 0) {
            errno = EISDIR;
            return -1;
        }
        std::string &b = blobs_[path];
        if (b.size() < (size_t)offset + len)
            b.resize((size_t)offset + len, '\0');
        memcpy(&b[(size_t)offset], data, len);
        return 0;
    }

    int truncate(const std::string &path, int64_t len) override
    {
        std::lock_guard<std::mutex> hold(mu_);
        auto b = blobs_.find(path);
        if (b == blobs_.end() || len < 0) {
            errno = ENOENT;
            return -1;
        }
        if ((size_t)len < b->second.size())
            b->second.resize((size_t)len);
        return 0;
    }

    int adopt(const std::string &path, int fd) override
    {
        std::string bytes;
        char buf[65536];
        if (puddle_fd_seek(fd, 0) != 0)
            return -1;
        for (int64_t r; (r = puddle_fd_read(fd, buf, sizeof buf)) != 0;) {
            if (r < 0)
                return -1;
            bytes.append(buf, (size_t)r);
        }
        std::lock_guard<std::mutex> hold(mu_);
        if (blobs_.count(path) || isFolder(path)) {
            errno = EEXIST;
            return -1;
        }
        blobs_[path] = std::move(bytes);
        return 0;
    }

private:
    bool isFolder(const std::string &path) const /* with mu_ held */
    {
        std::string prefix = path + "/";
        auto it = blobs_.lower_bound(prefix);
        return it != blobs_.end() && it->first.compare(0, prefix.size(), prefix) == 0;
    }

    std::mutex mu_;
    std::map<std::string, std::string> blobs_;
};

/* Bytes gathered, then put whole. */
class MemoryWriter final : public puddle_blob_writer {
public:
    MemoryWriter(puddle_storage *s, std::string path) : s_(s), path_(std::move(path)) {}
    int write(const void *data, size_t len) override
    {
        bytes_.append((const char *)data, len);
        return 0;
    }
    int commit() override { return s_->put(path_, bytes_.data(), bytes_.size()); }

private:
    puddle_storage *s_;
    std::string path_, bytes_;
};

puddle_blob_writer *Memory::create(const std::string &path)
{
    return new (std::nothrow) MemoryWriter(this, path);
}

/* ---- encryption at rest (the wiki's protocol/storage) ----
 * Once the history key is given, every blob is written encrypted but two: the keyring (it is what unlocks the rest) and the
 * identity's chain (public: everyone it talks to is given it, and a copy of it is how an identity is rebuilt from its
 * recovery phrase). A blob is told apart by its header, so one kept in the clear (an install from before, or one written
 * before it was unlocked) is still read as it is, and an encrypted one only with the key. */

static_assert(PUDDLE_BLOB_PIECE == PUDDLE_FRAME_MAX, "a piece is a frame");
constexpr int64_t kFrameRaw = PUDDLE_FRAME_MAX + PUDDLE_FRAME_OVERHEAD; /* a full frame on disk */
constexpr size_t kFrameLenMin = 12 + 16, kFrameLenMax = 12 + PUDDLE_FRAME_MAX + 16; /* what a frame's length may say */

bool encrypted_path(const std::string &p)
{
    if (p == "keyring.json" || p == "schema.json")
        return false;
    size_t slash = p.find('/');
    if (slash != std::string::npos && p.compare(0, 8, "identity") == 0 && p.compare(slash, std::string::npos, "/chain.jsonl") == 0)
        return false; /* identity/chain.jsonl, and a new one being put in place */
    return true;
}

const char *const kEncryptedNow[] = { "identity/keys", "state/owner-token" }; /* what puddle_storage_seal_pending looks at */

bool is_sealed(const char *raw, size_t n)
{
    return n >= PUDDLE_BLOB_HEADER_LEN && memcmp(raw, PUDDLE_BLOB_MAGIC, 4) == 0;
}

uint32_t be32(const unsigned char *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* the blob key of an encrypted blob whose header is `header` */
bool key_of(const unsigned char hk[32], const unsigned char *header, size_t n, unsigned char key[32])
{
    unsigned char salt[PUDDLE_BLOB_SALT_LEN];
    return puddle_blob_header_parse(header, n, salt) == 0 && puddle_blob_key(hk, salt, key) == 0;
}

/* a new header and its key */
bool new_header(const unsigned char hk[32], unsigned char header[PUDDLE_BLOB_HEADER_LEN], unsigned char key[32])
{
    unsigned char salt[PUDDLE_BLOB_SALT_LEN];
    return RAND_bytes(salt, sizeof salt) == 1 && puddle_blob_header(salt, header) == 0 && puddle_blob_key(hk, salt, key) == 0;
}

/* `len` bytes as frames of at most PUDDLE_FRAME_MAX (one empty frame if `len` is 0 and `empty_frame`), added to `out` */
bool seal_frames(const unsigned char key[32], const void *data, size_t len, bool empty_frame, std::string &out)
{
    for (size_t at = 0; at < len || (empty_frame && at == 0 && len == 0); empty_frame = false) {
        size_t take = len - at < PUDDLE_FRAME_MAX ? len - at : PUDDLE_FRAME_MAX;
        size_t o = out.size();
        out.resize(o + take + PUDDLE_FRAME_OVERHEAD);
        if (puddle_blob_seal_frame(key, NULL, (const char *)data + at, take, (unsigned char *)&out[o]) != 0)
            return false;
        at += take;
    }
    return true;
}

/* the whole of `data`, as an encrypted blob: a header with a new salt, then whole frames */
bool seal_blob(const unsigned char hk[32], const void *data, size_t len, std::string &out)
{
    unsigned char header[PUDDLE_BLOB_HEADER_LEN], key[32];
    bool ok = new_header(hk, header, key);
    if (ok) {
        out.assign((const char *)header, sizeof header);
        out.reserve(sizeof header + len + (len / PUDDLE_FRAME_MAX + 1) * PUDDLE_FRAME_OVERHEAD);
        ok = seal_frames(key, data, len, false, out);
    }
    OPENSSL_cleanse(key, sizeof key);
    return ok;
}

/* An encrypted blob's plaintext. A last frame cut short (an append that never finished) is left out, and `good` (when not NULL)
 * says where it starts, so it can be cut off (n if there is none). 0, or -1 (errno EBADMSG) if it is damaged or isn't one; with
 * `skip_bad` (a log, read record by record), a damaged frame is left out and reported, and the rest read. */
int open_blob(const unsigned char hk[32], const char *raw, size_t n, std::string &out, size_t *good = NULL, bool skip_bad = false,
              const char *what = "")
{
    unsigned char key[32];
    if (!key_of(hk, (const unsigned char *)raw, n, key)) {
        errno = EBADMSG;
        return -1;
    }
    out.clear();
    std::string frame(PUDDLE_FRAME_MAX, '\0');
    size_t at = PUDDLE_BLOB_HEADER_LEN, cut = n;
    int rc = 0;
    while (at < n) {
        size_t fl = 0, pl = 0;
        int r = puddle_blob_open_frame(key, (const unsigned char *)raw + at, n - at, &fl, (unsigned char *)&frame[0], &pl);
        if (r == 1) {
            cut = at; /* cut short */
            break;
        }
        if (r != 0) {
            uint32_t len = n - at >= 4 ? be32((const unsigned char *)raw + at) : 0;
            if (skip_bad && len >= kFrameLenMin && len <= kFrameLenMax && at + 4 + len <= n) {
                puddle_log(PUDDLE_LOG_WARN, "storage: %s: skipping a damaged frame at byte %zu", what, at);
                at += 4 + len;
                continue;
            }
            if (skip_bad)
                puddle_log(PUDDLE_LOG_ERROR, "storage: %s is damaged from byte %zu on: read up to there", what, at);
            errno = EBADMSG;
            rc = skip_bad ? 0 : -1;
            break;
        }
        out.append(frame.data(), pl);
        at += fl;
    }
    if (good)
        *good = cut;
    OPENSSL_cleanse(key, sizeof key);
    OPENSSL_cleanse(&frame[0], frame.size());
    return rc;
}

size_t sealed_max(size_t max) /* the longest an encrypted blob of at most `max` bytes can be */
{
    return max + PUDDLE_BLOB_HEADER_LEN + (max / PUDDLE_FRAME_MAX + 1) * PUDDLE_FRAME_OVERHEAD;
}

/* the first bytes of a blob, as the driver keeps it: how many were read (0 if none or no blob), -1 on error */
int64_t read_head(puddle_storage *s, const std::string &path, unsigned char head[PUDDLE_BLOB_HEADER_LEN], int64_t *raw_size)
{
    *raw_size = -1;
    puddle_reader *rd = s->open(path);
    if (!rd)
        return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    *raw_size = rd->size();
    int64_t got = rd->read(0, head, PUDDLE_BLOB_HEADER_LEN);
    delete rd;
    return got;
}

/* ---- reading an encrypted blob from any offset ----
 * A blob written whole has full frames but the last, so frame i is found by arithmetic; that is assumed until a frame says
 * otherwise. An appended blob's frames are of any size, so then their lengths are read through once, into an index. */
class SealedReader final : public puddle_reader {
public:
    SealedReader(puddle_reader *raw, const unsigned char key[32]) : raw_(raw) { memcpy(key_, key, 32); }
    ~SealedReader() override
    {
        OPENSSL_cleanse(key_, sizeof key_);
        if (!cache_.empty())
            OPENSSL_cleanse(&cache_[0], cache_.size());
        delete raw_;
    }

    /* how big it is: false if it is damaged */
    bool init()
    {
        int64_t raw = raw_->size(), n = raw - PUDDLE_BLOB_HEADER_LEN;
        if (n <= 0) {
            size_ = 0;
            return n == 0;
        }
        int64_t full = n / kFrameRaw, rem = n % kFrameRaw;
        int64_t last = rem ? full : full - 1, last_len = rem ? rem : kFrameRaw; /* the last frame, by arithmetic */
        unsigned char b[4];
        if ((rem == 0 || rem >= (int64_t)PUDDLE_FRAME_OVERHEAD) &&
            raw_->read(PUDDLE_BLOB_HEADER_LEN + last * kFrameRaw, b, 4) == 4 && (int64_t)be32(b) + 4 == last_len &&
            (last == 0 || (raw_->read(PUDDLE_BLOB_HEADER_LEN, b, 4) == 4 && be32(b) == kFrameLenMax))) {
            size_ = last * PUDDLE_FRAME_MAX + (last_len - PUDDLE_FRAME_OVERHEAD);
            return true;
        }
        return scan();
    }

    int64_t size() const override { return size_; }

    int64_t read(int64_t offset, void *buf, size_t len) override
    {
        if (offset < 0)
            return -1;
        std::lock_guard<std::mutex> hold(mu_);
        size_t got = 0;
        while (got < len && offset + (int64_t)got < size_) {
            int64_t at = offset + (int64_t)got;
            int64_t start;
            if (!frameAt(at, &start))
                return -1;
            size_t from = (size_t)(at - start), take = cache_.size() - from;
            if (take > len - got)
                take = len - got;
            memcpy((char *)buf + got, cache_.data() + from, take);
            got += take;
        }
        return (int64_t)got;
    }

private:
    /* every frame's place, from its length */
    bool scan()
    {
        fixed_ = false;
        index_.clear();
        int64_t raw = raw_->size(), at = PUDDLE_BLOB_HEADER_LEN, plain = 0;
        unsigned char b[4];
        while (at + 4 <= raw && raw_->read(at, b, 4) == 4) {
            uint32_t fl = be32(b);
            if (fl < kFrameLenMin || fl > kFrameLenMax) {
                errno = EBADMSG;
                return false;
            }
            if (at + 4 + (int64_t)fl > raw)
                break; /* cut short */
            if (fl > kFrameLenMin) /* an empty frame holds nothing to find */
                index_.push_back({ at, plain });
            plain += fl - (int64_t)kFrameLenMin;
            at += 4 + fl;
        }
        size_ = plain;
        return true;
    }

    /* the frame holding plaintext byte `at`, decrypted into cache_; where its plaintext starts in *start */
    bool frameAt(int64_t at, int64_t *start)
    {
        if (cacheStart_ >= 0 && at >= cacheStart_ && at < cacheStart_ + (int64_t)cache_.size()) {
            *start = cacheStart_;
            return true;
        }
        int64_t raw_at, plain_at;
        if (fixed_) {
            int64_t i = at / PUDDLE_FRAME_MAX;
            raw_at = PUDDLE_BLOB_HEADER_LEN + i * kFrameRaw;
            plain_at = i * PUDDLE_FRAME_MAX;
        } else {
            size_t lo = 0, hi = index_.size();
            while (hi - lo > 1) { /* the last frame starting at or before `at` */
                size_t mid = (lo + hi) / 2;
                (index_[mid].second <= at ? lo : hi) = mid;
            }
            if (index_.empty())
                return false;
            raw_at = index_[lo].first;
            plain_at = index_[lo].second;
        }
        unsigned char b[4];
        if (raw_->read(raw_at, b, 4) != 4)
            return false;
        uint32_t fl = be32(b);
        if (fixed_) {
            int64_t want = size_ - plain_at < PUDDLE_FRAME_MAX ? size_ - plain_at : PUDDLE_FRAME_MAX;
            if ((int64_t)fl != want + (int64_t)kFrameLenMin)
                return scan() && frameAt(at, start); /* not laid out whole after all */
        }
        if (fl < kFrameLenMin || fl > kFrameLenMax)
            return false;
        std::string frame(4 + fl, '\0');
        if (raw_->read(raw_at, &frame[0], frame.size()) != (int64_t)frame.size())
            return false;
        cache_.resize(PUDDLE_FRAME_MAX);
        size_t used = 0, pl = 0;
        if (puddle_blob_open_frame(key_, (const unsigned char *)frame.data(), frame.size(), &used, (unsigned char *)&cache_[0], &pl) != 0) {
            cacheStart_ = -1;
            cache_.clear();
            errno = EBADMSG;
            return false;
        }
        cache_.resize(pl);
        cacheStart_ = plain_at;
        *start = plain_at;
        return pl > 0;
    }

    std::mutex mu_;
    puddle_reader *raw_;
    unsigned char key_[32];
    int64_t size_ = 0;
    bool fixed_ = true;
    std::vector<std::pair<int64_t, int64_t>> index_; /* (where a frame starts on disk, where its plaintext starts) */
    std::string cache_;
    int64_t cacheStart_ = -1;
};

/* Open a blob to read: an encrypted one through its key, one in the clear as it is. NULL (errno ENOENT none, EACCES
 * encrypted and no key, EBADMSG damaged). */
puddle_reader *open_blob_reader(puddle_storage *s, const std::string &path)
{
    puddle_reader *raw = s->open(path);
    if (!raw || !encrypted_path(path))
        return raw;
    unsigned char head[PUDDLE_BLOB_HEADER_LEN];
    if (raw->read(0, head, sizeof head) != (int64_t)sizeof head || !is_sealed((const char *)head, sizeof head))
        return raw;
    unsigned char key[32];
    if (!s->keyed || !key_of(s->hk, head, sizeof head, key)) {
        delete raw;
        errno = s->keyed ? EBADMSG : EACCES;
        return NULL;
    }
    SealedReader *r = new (std::nothrow) SealedReader(raw, key);
    OPENSSL_cleanse(key, sizeof key);
    if (!r) {
        delete raw;
        return NULL;
    }
    if (!r->init()) {
        delete r;
        errno = EBADMSG;
        return NULL;
    }
    return r;
}

int put_blob(puddle_storage *s, const std::string &path, const void *data, size_t len)
{
    if (!s->keyed || !encrypted_path(path))
        return s->put(path, data, len);
    std::string sealed;
    if (!seal_blob(s->hk, data, len, sealed))
        return -1;
    return s->put(path, sealed.data(), sealed.size());
}

/* get, and with `trim` an append that never finished cut off on disk too: an encrypted blob's last frame cut short, or in one
 * kept in the clear whatever follows its last newline */
int get_blob(puddle_storage *s, const std::string &path, size_t max, char **data, size_t *len, bool trim = false, bool log = false)
{
    *data = NULL;
    *len = 0;
    if (!encrypted_path(path) && !trim && !log)
        return s->get(path, max, data, len);
    char *raw;
    size_t n;
    int rc = s->get(path, sealed_max(max), &raw, &n);
    if (rc != 0)
        return rc;
    if (!encrypted_path(path) || !is_sealed(raw, n)) { /* in the clear */
        if (n > max) {
            free(raw);
            errno = EFBIG;
            return -1;
        }
        if (trim && n > 0 && raw[n - 1] != '\n') {
            size_t keep = n;
            while (keep > 0 && raw[keep - 1] != '\n')
                keep--;
            if (s->truncate(path, (int64_t)keep) == 0) {
                n = keep;
                raw[n] = '\0';
            }
        }
        *data = raw;
        *len = n;
        return 0;
    }
    std::string plain;
    size_t good = n;
    rc = s->keyed ? open_blob(s->hk, raw, n, plain, &good, log, path.c_str()) : (errno = EACCES, -1);
    free(raw);
    if (rc == 0 && trim && good < n)
        s->truncate(path, (int64_t)good);
    if (rc == 0 && plain.size() > max) {
        errno = EFBIG;
        rc = -1;
    }
    if (rc == 0) {
        *data = copy_out(plain.data(), plain.size());
        *len = plain.size();
        rc = *data ? 0 : -1;
    }
    if (!plain.empty())
        OPENSSL_cleanse(&plain[0], plain.size());
    return rc;
}

/* Each append is one frame (several if it is longer than a frame). Adding to a blob still kept in the clear first encrypts
 * what is there, so nothing new is ever written in the clear once the key is given. */
int append_blob(puddle_storage *s, const std::string &path, const void *data, size_t len)
{
    if (!s->keyed || !encrypted_path(path))
        return s->append(path, data, len);
    unsigned char head[PUDDLE_BLOB_HEADER_LEN], key[32];
    int64_t raw_size;
    int64_t got = read_head(s, path, head, &raw_size);
    if (got < 0)
        return -1;
    if (raw_size > 0 && !is_sealed((const char *)head, (size_t)got)) { /* in the clear: all of it encrypted, with this added */
        char *old;
        size_t n;
        if (s->get(path, kGetMax, &old, &n) != 0)
            return -1;
        std::string all(old, n);
        OPENSSL_cleanse(old, n);
        free(old);
        all.append((const char *)data, len);
        int rc = put_blob(s, path, all.data(), all.size());
        OPENSSL_cleanse(&all[0], all.size());
        return rc;
    }
    std::string out;
    if (raw_size <= 0) { /* new: the header goes with the first frame */
        if (!new_header(s->hk, head, key))
            return -1;
        out.assign((const char *)head, sizeof head);
        if (raw_size == 0 && s->truncate(path, 0) != 0)
            return -1;
    } else if (!key_of(s->hk, head, (size_t)got, key)) {
        errno = EBADMSG;
        return -1;
    }
    bool ok = seal_frames(key, data, len, true, out);
    OPENSSL_cleanse(key, sizeof key);
    return ok ? s->append(path, out.data(), out.size()) : -1;
}

/* A blob written a piece at a time, encrypted as it goes: the header, then a frame for each PUDDLE_FRAME_MAX bytes, into the
 * driver's own writer (so nothing is in place until it is committed). */
class SealingWriter final : public puddle_blob_writer {
public:
    SealingWriter(puddle_blob_writer *inner, const unsigned char key[32]) : inner_(inner) { memcpy(key_, key, 32); }
    ~SealingWriter() override
    {
        OPENSSL_cleanse(key_, sizeof key_);
        if (!buf_.empty())
            OPENSSL_cleanse(&buf_[0], buf_.size());
        delete inner_;
    }
    int write(const void *data, size_t len) override
    {
        const char *p = (const char *)data;
        while (len) {
            size_t take = PUDDLE_FRAME_MAX - buf_.size() < len ? PUDDLE_FRAME_MAX - buf_.size() : len;
            buf_.append(p, take);
            p += take;
            len -= take;
            if (buf_.size() == PUDDLE_FRAME_MAX && flush() != 0)
                return -1;
        }
        return 0;
    }
    int commit() override
    {
        if (!buf_.empty() && flush() != 0)
            return -1;
        int rc = inner_->commit();
        delete inner_;
        inner_ = nullptr;
        return rc;
    }

private:
    int flush()
    {
        std::string frame;
        bool ok = seal_frames(key_, buf_.data(), buf_.size(), false, frame);
        OPENSSL_cleanse(&buf_[0], buf_.size());
        buf_.clear();
        return ok ? inner_->write(frame.data(), frame.size()) : -1;
    }

    puddle_blob_writer *inner_;
    unsigned char key_[32];
    std::string buf_;
};

puddle_blob_writer *create_blob(puddle_storage *s, const std::string &path)
{
    puddle_blob_writer *inner = s->create(path);
    if (!inner || !s->keyed || !encrypted_path(path))
        return inner;
    unsigned char head[PUDDLE_BLOB_HEADER_LEN], key[32];
    if (!new_header(s->hk, head, key) || inner->write(head, sizeof head) != 0) {
        delete inner;
        return NULL;
    }
    puddle_blob_writer *w = new (std::nothrow) SealingWriter(inner, key);
    OPENSSL_cleanse(key, sizeof key);
    if (!w)
        delete inner;
    return w;
}

int einval()
{
    errno = EINVAL;
    return -1;
}

} // namespace

namespace {
std::mutex g_remembered_mu;
unsigned char g_remembered[PUDDLE_HISTORY_KEY_LEN];
std::string g_remembered_dir; /* "" for none */
} // namespace

void puddle_storage_remember_history_key(const char *data_dir, const unsigned char *hk)
{
    std::lock_guard<std::mutex> hold(g_remembered_mu);
    if (hk && data_dir && *data_dir) {
        memcpy(g_remembered, hk, sizeof g_remembered);
        g_remembered_dir = data_dir;
    } else {
        OPENSSL_cleanse(g_remembered, sizeof g_remembered);
        g_remembered_dir.clear();
    }
}

puddle_storage *puddle_storage_open_files(const char *data_dir, char *err, size_t errlen)
{
    /* nothing is made until something is kept, so only looking (is there an identity here?) leaves no folder behind */
    if (!data_dir || !*data_dir || (puddle_path_exists(data_dir) && !puddle_path_is_dir(data_dir))) {
        if (err)
            snprintf(err, errlen, "%s is not a folder", data_dir && *data_dir ? data_dir : "(no data folder)");
        errno = ENOTDIR;
        return NULL;
    }
    puddle_storage *s = new (std::nothrow) Files(data_dir);
    if (!s && err)
        snprintf(err, errlen, "out of memory");
    std::lock_guard<std::mutex> hold(g_remembered_mu);
    if (s && !g_remembered_dir.empty() && g_remembered_dir == data_dir)
        puddle_storage_set_history_key(s, g_remembered);
    return s;
}

puddle_storage *puddle_storage_open_memory(void)
{
    return new (std::nothrow) Memory();
}

void puddle_storage_close(puddle_storage *s)
{
    if (!s)
        return;
    for (auto it = s->attached.rbegin(); it != s->attached.rend(); ++it) /* before the driver goes: they may still use it */
        if (it->free_fn)
            it->free_fn(it->obj);
    s->attached.clear();
    OPENSSL_cleanse(s->hk, sizeof s->hk);
    delete s;
}

void *puddle_storage_attached(puddle_storage *s, const char *slot, void *(*make)(puddle_storage *s), void (*free_fn)(void *))
{
    std::lock_guard<std::mutex> hold(s->attach_mu);
    for (auto &a : s->attached)
        if (a.slot == slot)
            return a.obj;
    if (!make)
        return NULL;
    void *obj = make(s);
    if (obj)
        s->attached.push_back({ slot, obj, free_fn });
    return obj;
}

/* ---- records and secrets ---- */

namespace {

/* a collection: names joined by '/' ("groups", "pond_dms/out"), under state/ */
bool collection_ok(const char *c)
{
    return path_ok(c) && strlen(c) <= 256;
}

/* Where a record is kept once the history key is there (storage.h, "records"): named by the tag of "<collection>/<key>", so
 * the key isn't shown, and holding "<key>\n" then the record, so it can be listed. "" without the key. */
std::string tagged_path(const puddle_storage *s, const char *collection, const char *key)
{
    char tag[PUDDLE_TAG_LEN + 1];
    std::string name = std::string(collection) + "/" + key;
    if (strcmp(collection, "state") == 0 || puddle_storage_tag(s, "record", name.c_str(), tag) != 0)
        return "";
    return record_folder(collection) + "/" + tag;
}

bool is_tag(const std::string &n)
{
    if (n.size() != PUDDLE_TAG_LEN)
        return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '2' && c <= '7')))
            return false;
    return true;
}

/* a tagged record's stored bytes: its key and the record, if the key is one and its tag is `tag` */
bool split_tagged(const puddle_storage *s, const char *collection, const std::string &tag, const char *raw, size_t n, std::string &key,
                  size_t &body)
{
    const char *nl = (const char *)memchr(raw, '\n', n);
    if (!nl)
        return false;
    key.assign(raw, (size_t)(nl - raw));
    body = (size_t)(nl - raw) + 1;
    if (!name_ok(key.c_str()))
        return false;
    std::string p = tagged_path(s, collection, key.c_str());
    return !p.empty() && p.compare(p.size() - tag.size(), tag.size(), tag) == 0;
}

} // namespace

int puddle_record_put(puddle_storage *s, const char *collection, const char *key, const void *data, size_t len)
{
    if (!collection_ok(collection) || !name_ok(key))
        return einval();
    std::string tagged = tagged_path(s, collection, key);
    if (tagged.empty())
        return put_blob(s, record_path(collection, key), data, len);
    std::string body = std::string(key) + "\n";
    body.append((const char *)data, len);
    int rc = put_blob(s, tagged, body.data(), body.size());
    OPENSSL_cleanse(&body[0], body.size());
    if (rc != 0)
        return -1;
    std::string legacy = record_path(collection, key); /* kept by its key before (storage/migrate.h): gone now */
    if (s->exists(legacy) == 1 && s->remove(legacy) != 0)
        return -1;
    return 0;
}

int puddle_record_get(puddle_storage *s, const char *collection, const char *key, char **data, size_t *len)
{
    if (!collection_ok(collection) || !name_ok(key))
        return einval();
    std::string tagged = tagged_path(s, collection, key);
    if (!tagged.empty()) {
        char *raw;
        size_t n;
        int rc = get_blob(s, tagged, kGetMax, &raw, &n);
        if (rc < 0)
            return -1;
        if (rc == 0) {
            std::string k;
            size_t body;
            std::string tag = tagged.substr(tagged.rfind('/') + 1);
            bool ok = split_tagged(s, collection, tag, raw, n, k, body) && k == key;
            if (ok) {
                memmove(raw, raw + body, n - body);
                raw[n - body] = '\0';
                *data = raw;
                *len = n - body;
                return 0;
            }
            free(raw);
            errno = EIO;
            return -1;
        }
    }
    return get_blob(s, record_path(collection, key), kGetMax, data, len); /* not moved to its tag yet */
}

int puddle_record_remove(puddle_storage *s, const char *collection, const char *key)
{
    if (!collection_ok(collection) || !name_ok(key))
        return einval();
    std::string tagged = tagged_path(s, collection, key);
    if (!tagged.empty() && s->remove(tagged) != 0)
        return -1;
    return s->remove(record_path(collection, key));
}

int puddle_record_each(puddle_storage *s, const char *collection, puddle_record_fn fn, void *user)
{
    if (!collection_ok(collection))
        return einval();
    bool state = !strcmp(collection, "state");
    std::string folder = record_folder(collection);
    std::vector<std::pair<std::string, bool>> names;
    if (s->list(folder, names) != 0)
        return -1;
    /* tagged ones first, so one also still kept by its key (a move cut short) is read once, as the newer */
    std::sort(names.begin(), names.end(), [](const auto &a, const auto &b) { return is_tag(a.first) > is_tag(b.first); });
    std::set<std::string> seen;
    for (const auto &[file, is_folder] : names) {
        if (is_folder)
            continue;
        bool tagged = !state && is_tag(file);
        std::string key = file;
        if (!state && !tagged) {
            if (file.size() <= 5 || file.compare(file.size() - 5, 5, ".json") != 0)
                continue; /* anything that is not <key>.json */
            key = file.substr(0, file.size() - 5);
        }
        if (!tagged && (!name_ok(key.c_str()) || seen.count(key)))
            continue;
        char *data;
        size_t len;
        if (get_blob(s, folder + "/" + file, kGetMax, &data, &len) != 0)
            continue;
        const char *body = data;
        if (tagged) {
            size_t at;
            if (!split_tagged(s, collection, file, data, len, key, at) || seen.count(key)) {
                free(data);
                continue;
            }
            body += at;
            len -= at;
        }
        seen.insert(key);
        int stop = fn(user, key.c_str(), body, len);
        free(data);
        if (stop)
            break;
    }
    return 0;
}

int puddle_record_legacy_count(puddle_storage *s)
{
    std::vector<std::string> todo = { "state" };
    int n = 0;
    while (!todo.empty()) {
        std::string dir = todo.back();
        todo.pop_back();
        std::vector<std::pair<std::string, bool>> names;
        if (s->list(dir, names) != 0)
            return -1;
        for (const auto &[name, folder] : names)
            if (folder)
                todo.push_back(dir + "/" + name);
            else if (dir != "state" && name.size() > 5 && name.compare(name.size() - 5, 5, ".json") == 0)
                n++;
    }
    return n;
}

int puddle_record_move_legacy(puddle_storage *s, int (*step)(void *ctx), void *ctx)
{
    if (!s->keyed)
        return -1;
    std::vector<std::string> todo = { "state" };
    std::vector<std::pair<std::string, std::string>> items; /* collection, key */
    while (!todo.empty()) {
        std::string dir = todo.back();
        todo.pop_back();
        std::vector<std::pair<std::string, bool>> names;
        if (s->list(dir, names) != 0)
            return -1;
        for (const auto &[name, folder] : names)
            if (folder)
                todo.push_back(dir + "/" + name);
            else if (dir != "state" && name.size() > 5 && name.compare(name.size() - 5, 5, ".json") == 0)
                items.emplace_back(dir.substr(6), name.substr(0, name.size() - 5));
    }
    for (const auto &[coll, key] : items) {
        if (collection_ok(coll.c_str()) && name_ok(key.c_str())) {
            char *data;
            size_t len;
            int rc = get_blob(s, record_path(coll.c_str(), key.c_str()), kGetMax, &data, &len);
            if (rc < 0)
                return -1;
            if (rc == 0) { /* put by its tag, which takes away the one kept by its key */
                rc = puddle_record_put(s, coll.c_str(), key.c_str(), data, len);
                OPENSSL_cleanse(data, len);
                free(data);
                if (rc != 0)
                    return -1;
            }
        }
        if (step && step(ctx))
            return 1;
    }
    return 0;
}

int puddle_secret_put(puddle_storage *s, const char *name, const void *data, size_t len)
{
    return puddle_record_put(s, "state", name, data, len);
}

int puddle_secret_get(puddle_storage *s, const char *name, char **data, size_t *len)
{
    return puddle_record_get(s, "state", name, data, len);
}

/* ---- blobs ---- */

int puddle_blob_put(puddle_storage *s, const char *path, const void *data, size_t len)
{
    return path_ok(path) ? put_blob(s, path, data, len) : einval();
}

int puddle_blob_get(puddle_storage *s, const char *path, size_t max, char **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    return path_ok(path) ? get_blob(s, path, max ? max : kGetMax, data, len) : einval();
}

int puddle_blob_append(puddle_storage *s, const char *path, const void *data, size_t len)
{
    return path_ok(path) ? append_blob(s, path, data, len) : einval();
}

int puddle_blob_exists(puddle_storage *s, const char *path)
{
    return path_ok(path) ? s->exists(path) : 0;
}

int puddle_blob_remove(puddle_storage *s, const char *path)
{
    return path_ok(path) ? s->remove(path) : einval();
}

int puddle_blob_remove_all(puddle_storage *s, const char *path)
{
    return path_ok(path) ? s->removeAll(path) : einval();
}

int puddle_blob_move(puddle_storage *s, const char *from, const char *to)
{
    return path_ok(from) && path_ok(to) ? s->move(from, to) : einval();
}

int puddle_blob_list(puddle_storage *s, const char *path, puddle_blob_fn fn, void *user)
{
    if (!path_ok(path, true))
        return einval();
    std::vector<std::pair<std::string, bool>> names; /* fn may put or remove while it runs */
    if (s->list(path, names) != 0)
        return -1;
    for (const auto &[name, is_folder] : names)
        if (fn(user, name.c_str(), is_folder ? 1 : 0))
            break;
    return 0;
}

puddle_reader *puddle_blob_open(puddle_storage *s, const char *path)
{
    if (!path_ok(path)) {
        errno = EINVAL;
        return NULL;
    }
    return open_blob_reader(s, path);
}

puddle_blob_writer *puddle_blob_create(puddle_storage *s, const char *path)
{
    if (!path_ok(path)) {
        errno = EINVAL;
        return NULL;
    }
    return create_blob(s, path);
}

int64_t puddle_blob_size(puddle_storage *s, const char *path)
{
    if (!path_ok(path)) {
        errno = EINVAL;
        return -1;
    }
    puddle_reader *r = open_blob_reader(s, path);
    if (!r)
        return -1;
    int64_t n = r->size();
    delete r;
    return n;
}

int puddle_blob_write_at(puddle_storage *s, const char *path, int64_t offset, const void *data, size_t len)
{
    if (!path_ok(path) || offset < 0 || offset % PUDDLE_FRAME_MAX != 0)
        return einval();
    if (!s->keyed || !encrypted_path(path))
        return s->writeAt(path, offset, data, len);
    unsigned char head[PUDDLE_BLOB_HEADER_LEN], key[32];
    int64_t raw_size;
    int64_t got = read_head(s, path, head, &raw_size);
    if (got < 0)
        return -1;
    if (raw_size > 0 && !is_sealed((const char *)head, (size_t)got))
        return s->writeAt(path, offset, data, len); /* begun in the clear, before it was unlocked: finished so */
    if (raw_size <= 0) {
        if (!new_header(s->hk, head, key) || s->writeAt(path, 0, head, sizeof head) != 0)
            return -1;
    } else if (!key_of(s->hk, head, (size_t)got, key)) {
        errno = EBADMSG;
        return -1;
    }
    std::string frames;
    bool ok = seal_frames(key, data, len, false, frames);
    OPENSSL_cleanse(key, sizeof key);
    int64_t raw_at = PUDDLE_BLOB_HEADER_LEN + offset / PUDDLE_FRAME_MAX * kFrameRaw;
    return ok ? s->writeAt(path, raw_at, frames.data(), frames.size()) : -1;
}

int puddle_blob_read_at(puddle_storage *s, const char *path, int64_t offset, size_t len, void *out)
{
    if (!path_ok(path) || offset < 0 || offset % PUDDLE_FRAME_MAX != 0)
        return einval();
    puddle_reader *raw = s->open(path);
    if (!raw)
        return errno == ENOENT || errno == ENOTDIR ? 1 : -1;
    unsigned char head[PUDDLE_BLOB_HEADER_LEN];
    int rc = -1;
    if (!encrypted_path(path) || raw->read(0, head, sizeof head) != (int64_t)sizeof head || !is_sealed((const char *)head, sizeof head)) {
        rc = raw->read(offset, out, len) == (int64_t)len ? 0 : -1;
        delete raw;
        return rc;
    }
    unsigned char key[32];
    if (!s->keyed || !key_of(s->hk, head, sizeof head, key)) {
        delete raw;
        errno = s->keyed ? EBADMSG : EACCES;
        return -1;
    }
    /* frame by frame where a blob written whole has them: what is asked for was written so, whatever is missing elsewhere */
    std::string frame(kFrameRaw, '\0');
    std::vector<unsigned char> plain(PUDDLE_FRAME_MAX);
    size_t got = 0;
    int64_t raw_at = PUDDLE_BLOB_HEADER_LEN + offset / PUDDLE_FRAME_MAX * kFrameRaw;
    rc = 0;
    while (got < len) {
        int64_t r = raw->read(raw_at, &frame[0], frame.size());
        size_t used = 0, pl = 0;
        if (r < (int64_t)kFrameLenMin + 4 ||
            puddle_blob_open_frame(key, (const unsigned char *)frame.data(), (size_t)r, &used, plain.data(), &pl) != 0 || pl == 0 ||
            (pl < PUDDLE_FRAME_MAX && got + pl < len)) {
            errno = EBADMSG;
            rc = -1;
            break;
        }
        size_t take = pl < len - got ? pl : len - got;
        memcpy((char *)out + got, plain.data(), take);
        got += take;
        raw_at += kFrameRaw;
    }
    OPENSSL_cleanse(key, sizeof key);
    OPENSSL_cleanse(plain.data(), plain.size());
    delete raw;
    return rc;
}

int puddle_blob_put_fd(puddle_storage *s, const char *path, int fd, int *cloned)
{
    if (cloned)
        *cloned = 0;
    if (!path_ok(path))
        return einval();
    if (!s->keyed || !encrypted_path(path)) {
        int how = s->adopt(path, fd);
        if (how >= 0 && cloned)
            *cloned = how;
        return how < 0 ? -1 : 0;
    }
    if (s->exists(path)) {
        errno = EEXIST;
        return -1;
    }
    puddle_blob_writer *w = create_blob(s, path);
    if (!w || puddle_fd_seek(fd, 0) != 0) {
        delete w;
        return -1;
    }
    std::vector<char> buf(1 << 20);
    for (int64_t r; (r = puddle_fd_read(fd, buf.data(), buf.size())) != 0;)
        if (r < 0 || w->write(buf.data(), (size_t)r) != 0) {
            delete w;
            return -1;
        }
    int rc = w->commit();
    delete w;
    return rc;
}

int puddle_blob_get_log(puddle_storage *s, const char *path, size_t max, int trim, char **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    return path_ok(path) ? get_blob(s, path, max ? max : kGetMax, data, len, trim != 0, true) : einval();
}

int puddle_storage_tag(const puddle_storage *s, const char *kind, const char *name, char out[PUDDLE_TAG_LEN + 1])
{
    if (!s->keyed)
        return -1;
    return puddle_history_tag(s->hk, kind, name, out) == 0 ? 0 : -1;
}

/* ---- the history key ---- */

void puddle_storage_set_history_key(puddle_storage *s, const unsigned char *hk)
{
    if (hk) {
        memcpy(s->hk, hk, PUDDLE_HISTORY_KEY_LEN);
        s->keyed = true;
    } else {
        OPENSSL_cleanse(s->hk, sizeof s->hk);
        s->keyed = false;
    }
}

int puddle_storage_scratch(const char *data_dir, const char *name, char *out, size_t cap)
{
    const std::string dir = std::string(data_dir) + "/" PUDDLE_TRASH_DIR;
    puddle_mkdir_p(dir.c_str());
    const int n = snprintf(out, cap, "%s/%s", dir.c_str(), name);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int puddle_storage_trash_leftovers(puddle_storage *s, int64_t older_than_ms, puddle_trash_report *r)
{
    puddle_trash_report scratch = {};
    puddle_trash_report &out = r ? *r : scratch;
    out = puddle_trash_report{};
    return s->trashLeftovers(puddle_wall_ms() - (older_than_ms > 0 ? older_than_ms : 0), out);
}

int puddle_storage_keyed(const puddle_storage *s)
{
    return s->keyed ? 1 : 0;
}

int puddle_storage_history_key(const puddle_storage *s, unsigned char out[32])
{
    if (!s->keyed)
        return -1;
    memcpy(out, s->hk, PUDDLE_HISTORY_KEY_LEN);
    return 0;
}

int puddle_storage_seal_pending(puddle_storage *s)
{
    if (!s->keyed)
        return -1;
    int sealed = 0;
    for (const char *path : kEncryptedNow) {
        char *raw;
        size_t n;
        int rc = s->get(path, kGetMax, &raw, &n);
        if (rc == 1)
            continue;
        if (rc != 0)
            return -1;
        bool plain = !is_sealed(raw, n);
        rc = plain ? put_blob(s, path, raw, n) : 0;
        OPENSSL_cleanse(raw, n);
        free(raw);
        if (rc != 0)
            return -1;
        sealed += plain ? 1 : 0;
    }
    return sealed;
}

int puddle_blob_in_clear(puddle_storage *s, const char *path)
{
    if (!path_ok(path) || !encrypted_path(path))
        return 0;
    unsigned char head[PUDDLE_BLOB_HEADER_LEN];
    int64_t raw_size;
    int64_t got = read_head(s, path, head, &raw_size);
    if (got < 0)
        return -1;
    return raw_size > 0 && !is_sealed((const char *)head, (size_t)got) ? 1 : 0;
}

int puddle_blob_write(puddle_blob_writer *w, const void *data, size_t len)
{
    return w->write(data, len);
}

int puddle_blob_commit(puddle_blob_writer *w)
{
    int rc = w->commit();
    delete w;
    return rc;
}

void puddle_blob_abort(puddle_blob_writer *w)
{
    delete w;
}

/* ---- readers ---- */

int64_t puddle_reader_size(const puddle_reader *r)
{
    return r->size();
}

int64_t puddle_reader_read(puddle_reader *r, int64_t offset, void *buf, size_t len)
{
    return r->read(offset, buf, len);
}

void puddle_reader_close(puddle_reader *r)
{
    delete r;
}

puddle_reader *puddle_reader_from_fd(int fd)
{
    int64_t size = puddle_fd_size(fd);
    if (size < 0) {
        puddle_fd_close(fd);
        return NULL;
    }
    puddle_reader *r = new (std::nothrow) FdReader(fd, size);
    if (!r)
        puddle_fd_close(fd);
    return r;
}
