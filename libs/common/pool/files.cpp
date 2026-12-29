#include "pool/files.hpp"
#include "base/log.h"

#include "pool/crypt.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace puddle::pool {

static std::string folder(const std::string &pool, const std::string &blob = "")
{
    return "pool_files/" + pool + (blob.empty() ? "" : "/" + blob);
}

static std::string chunk_path(const std::string &pool, const std::string &blob, size_t n)
{
    return folder(pool, blob) + "/" + std::to_string(n);
}

size_t chunk_sealed_max()
{
    return pp_seal_answer_len(CHUNK_PLAIN);
}

/* how long chunk `n` of a sealed file of `size` bytes is; 0 if it has none */
static size_t chunk_len(int64_t size, size_t n)
{
    int64_t full = (int64_t)chunk_sealed_max(), left = size - (int64_t)n * full;
    return left <= 0 ? 0 : (size_t)std::min(left, full);
}

bool parse_manifest(const std::string &text, Manifest *out)
{
    Manifest m;
    std::string list;
    if (!json_get_int(text, "size", &m.size) || !json_get_raw(text, "chunks", &list) || m.size <= 0 || m.size > FILE_MAX)
        return false;
    for (const std::string &s : json_items(list)) {
        if (s.size() != 66 || s.substr(1, 64).find_first_not_of("0123456789abcdef") != std::string::npos)
            return false;
        m.chunks.push_back(s.substr(1, 64));
    }
    int64_t full = (int64_t)chunk_sealed_max();
    if ((int64_t)m.chunks.size() != (m.size + full - 1) / full)
        return false;
    *out = std::move(m);
    return true;
}

static bool put(puddle_storage *st, const std::string &path, const std::string &data)
{
    return puddle_blob_put(st, path.c_str(), data.data(), data.size()) == 0;
}

static bool get(puddle_storage *st, const std::string &path, size_t max, std::string *out)
{
    char *data = NULL;
    size_t len = 0;
    if (puddle_blob_get(st, path.c_str(), max, &data, &len) != 0)
        return false;
    out->assign(data, len);
    free(data);
    return true;
}

bool seal_file(puddle_storage *st, const std::string &pool, const std::function<long(void *, size_t)> &read, FileRef *out)
{
    if (!st || !new_key(&out->key))
        return false;
    std::string tmp = "tmp-" + random_hex(16), chunks, plain(CHUNK_PLAIN, '\0'), sealed(chunk_sealed_max(), '\0');
    int64_t size = 0, kept = 0;
    bool ok = true;
    for (size_t n = 0; ok; n++) {
        size_t have = 0;
        while (have < CHUNK_PLAIN) {
            long got = read(&plain[have], CHUNK_PLAIN - have);
            if (got < 0)
                ok = false;
            if (got <= 0)
                break;
            have += (size_t)got;
        }
        if (!ok || !have)
            break;
        size_t len = pp_seal_answer_len(have);
        ok = pp_seal_piece(out->key.data(), n, 0, plain.data(), have, (unsigned char *)&sealed[0]) == 0 &&
             kept + (int64_t)len <= FILE_MAX && put(st, chunk_path(pool, tmp, n), sealed.substr(0, len));
        chunks += (n ? ",\"" : "\"") + sha256_hex(sealed.substr(0, len)) + "\"";
        size += (int64_t)have;
        kept += (int64_t)len;
        if (have < CHUNK_PLAIN)
            break;
    }
    std::string manifest = "{\"size\":" + std::to_string(kept) + ",\"chunks\":[" + chunks + "]}";
    out->blob = sha256_hex(manifest);
    out->size = size;
    out->sealed = kept;
    ok = ok && size > 0 && put(st, folder(pool, tmp) + "/manifest", manifest) &&
         puddle_blob_move(st, folder(pool, tmp).c_str(), folder(pool, out->blob).c_str()) == 0;
    if (!ok)
        puddle_blob_remove_all(st, folder(pool, tmp).c_str());
    return ok;
}

bool get_manifest(puddle_storage *st, const std::string &pool, const std::string &blob, std::string *text)
{
    return st && get(st, folder(pool, blob) + "/manifest", 1024 * 1024, text);
}

bool put_manifest(puddle_storage *st, const std::string &pool, const std::string &blob, int64_t size, const std::string &text)
{
    Manifest m;
    return st && sha256_hex(text) == blob && parse_manifest(text, &m) && m.size == size &&
           put(st, folder(pool, blob) + "/manifest", text);
}

bool get_chunk(puddle_storage *st, const std::string &pool, const std::string &blob, size_t n, std::string *data)
{
    std::string text;
    Manifest m;
    if (!st || !get(st, chunk_path(pool, blob, n), chunk_sealed_max(), data))
        return false;
    /* never serve or open one that has gone bad where it is kept: dropped, it is fetched again as any missing one is */
    if (get_manifest(st, pool, blob, &text) && parse_manifest(text, &m) && n < m.chunks.size() && sha256_hex(*data) != m.chunks[n]) {
        puddle_log(PUDDLE_LOG_WARN, "pool %.12s: a chunk of file %.12s went bad on disk; dropped, to be fetched again", pool.c_str(),
                   blob.c_str());
        puddle_blob_remove(st, chunk_path(pool, blob, n).c_str());
        data->clear();
        return false;
    }
    return true;
}

bool put_chunk(puddle_storage *st, const std::string &pool, const std::string &blob, size_t n, const std::string &data)
{
    std::string text;
    Manifest m;
    return get_manifest(st, pool, blob, &text) && parse_manifest(text, &m) && n < m.chunks.size() &&
           data.size() == chunk_len(m.size, n) && sha256_hex(data) == m.chunks[n] && put(st, chunk_path(pool, blob, n), data);
}

bool open_chunk(puddle_storage *st, const std::string &pool, const std::string &blob, size_t n, const Key &key,
                std::string *plain)
{
    std::string sealed;
    if (!get_chunk(st, pool, blob, n, &sealed))
        return false;
    plain->assign(sealed.size(), '\0');
    size_t len = 0;
    if (pp_open_piece(key.data(), n, 0, (const unsigned char *)sealed.data(), sealed.size(), (unsigned char *)&(*plain)[0],
                      &len) != 0)
        return false;
    plain->resize(len);
    return true;
}

bool missing_chunks(puddle_storage *st, const std::string &pool, const std::string &blob, std::vector<size_t> *out)
{
    std::string text;
    Manifest m;
    out->clear();
    if (!get_manifest(st, pool, blob, &text) || !parse_manifest(text, &m))
        return false;
    for (size_t n = 0; n < m.chunks.size(); n++)
        if (puddle_blob_exists(st, chunk_path(pool, blob, n).c_str()) != 1)
            out->push_back(n);
    return true;
}

bool whole_file(puddle_storage *st, const std::string &pool, const std::string &blob)
{
    std::vector<size_t> missing;
    return missing_chunks(st, pool, blob, &missing) && missing.empty();
}

void remove_file(puddle_storage *st, const std::string &pool, const std::string &blob)
{
    if (st)
        puddle_blob_remove_all(st, folder(pool, blob).c_str());
}

void remove_pool_files(puddle_storage *st, const std::string &pool)
{
    if (st)
        puddle_blob_remove_all(st, folder(pool).c_str());
}

std::vector<std::string> kept_files(puddle_storage *st, const std::string &pool)
{
    std::vector<std::string> out;
    if (st)
        puddle_blob_list(
            st, folder(pool).c_str(),
            [](void *user, const char *name, int) {
                if (strlen(name) == 64) /* not one still being sealed */
                    ((std::vector<std::string> *)user)->push_back(name);
                return 0;
            },
            &out);
    return out;
}

} // namespace puddle::pool
