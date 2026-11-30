/* storage/storage.h: the interface, and its two drivers. A driver keeps blobs; records and secrets are blobs at fixed
 * paths, so both drivers lay them out the same way. */
#include "storage/storage.h"

#include "platform/fsutil.h"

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

private:
    std::string full(const std::string &path) const { return path.empty() ? root_ : root_ + "/" + path; }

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

int einval()
{
    errno = EINVAL;
    return -1;
}

} // namespace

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
    return s;
}

puddle_storage *puddle_storage_open_memory(void)
{
    return new (std::nothrow) Memory();
}

void puddle_storage_close(puddle_storage *s)
{
    delete s;
}

/* ---- records and secrets ---- */

int puddle_record_put(puddle_storage *s, const char *collection, const char *key, const void *data, size_t len)
{
    if (!name_ok(collection) || !name_ok(key))
        return einval();
    return s->put(record_path(collection, key), data, len);
}

int puddle_record_get(puddle_storage *s, const char *collection, const char *key, char **data, size_t *len)
{
    if (!name_ok(collection) || !name_ok(key))
        return einval();
    return s->get(record_path(collection, key), kGetMax, data, len);
}

int puddle_record_remove(puddle_storage *s, const char *collection, const char *key)
{
    if (!name_ok(collection) || !name_ok(key))
        return einval();
    return s->remove(record_path(collection, key));
}

int puddle_record_each(puddle_storage *s, const char *collection, puddle_record_fn fn, void *user)
{
    if (!name_ok(collection))
        return einval();
    bool state = !strcmp(collection, "state");
    std::string folder = record_folder(collection);
    std::vector<std::pair<std::string, bool>> names;
    if (s->list(folder, names) != 0)
        return -1;
    for (const auto &[file, is_folder] : names) {
        if (is_folder)
            continue;
        std::string key = file;
        if (!state) {
            if (file.size() <= 5 || file.compare(file.size() - 5, 5, ".json") != 0)
                continue; /* anything that is not <key>.json */
            key = file.substr(0, file.size() - 5);
        }
        if (!name_ok(key.c_str()))
            continue;
        char *data;
        size_t len;
        if (s->get(folder + "/" + file, kGetMax, &data, &len) != 0)
            continue;
        int stop = fn(user, key.c_str(), data, len);
        free(data);
        if (stop)
            break;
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
    return path_ok(path) ? s->put(path, data, len) : einval();
}

int puddle_blob_get(puddle_storage *s, const char *path, size_t max, char **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    return path_ok(path) ? s->get(path, max ? max : kGetMax, data, len) : einval();
}

int puddle_blob_append(puddle_storage *s, const char *path, const void *data, size_t len)
{
    return path_ok(path) ? s->append(path, data, len) : einval();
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
    return s->open(path);
}

puddle_blob_writer *puddle_blob_create(puddle_storage *s, const char *path)
{
    if (!path_ok(path)) {
        errno = EINVAL;
        return NULL;
    }
    return s->create(path);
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
