#pragma once

/* A Pool's files as a peer keeps them (the wiki's protocol/pools, "Files"): sealed under a key of their own, in chunks, named
 * by what they hold once sealed. So anyone can keep and check one without being able to read it; the key travels inside the
 * message that carries the file. Kept as blobs in the Puddle's storage, under pool_files/<pool>/<blob>/. */

#include "pool/event.hpp"
#include "storage/storage.h"

namespace puddle::pool {

constexpr size_t CHUNK_PLAIN = 256 * 1024;
size_t chunk_sealed_max(); /* a whole chunk, sealed */

/* What a message says of one of its files (sealed with its words). */
struct FileRef {
    std::string blob, name, mime;
    Key key{};
    int64_t size = 0;   /* of the file */
    int64_t sealed = 0; /* of what is kept and passed on */
};

struct Manifest {
    int64_t size = 0; /* sealed */
    std::vector<std::string> chunks; /* SHA-256 of each sealed chunk, hex */
};
bool parse_manifest(const std::string &text, Manifest *out);

/* Seal a file into the store: `read` fills a buffer and says how much, 0 at the end, -1 on error. `out` gets everything but
 * name and mime. False if it could not be read or kept, is empty, or is too big. */
bool seal_file(puddle_storage *st, const std::string &pool, const std::function<long(void *, size_t)> &read, FileRef *out);
/* Chunk `n` opened; false if it isn't here or isn't this file's. */
bool open_chunk(puddle_storage *st, const std::string &pool, const std::string &blob, size_t n, const Key &key,
                std::string *plain);

bool get_manifest(puddle_storage *st, const std::string &pool, const std::string &blob, std::string *text);
/* Keep it if it is this blob's and of `size`. */
bool put_manifest(puddle_storage *st, const std::string &pool, const std::string &blob, int64_t size, const std::string &text);
bool get_chunk(puddle_storage *st, const std::string &pool, const std::string &blob, size_t n, std::string *data);
/* Keep it if it is what the manifest says chunk `n` is. */
bool put_chunk(puddle_storage *st, const std::string &pool, const std::string &blob, size_t n, const std::string &data);
/* The chunks still wanted; false if there is no manifest yet. */
bool missing_chunks(puddle_storage *st, const std::string &pool, const std::string &blob, std::vector<size_t> *out);
bool whole_file(puddle_storage *st, const std::string &pool, const std::string &blob);
void remove_file(puddle_storage *st, const std::string &pool, const std::string &blob);
void remove_pool_files(puddle_storage *st, const std::string &pool);
std::vector<std::string> kept_files(puddle_storage *st, const std::string &pool);

} // namespace puddle::pool
