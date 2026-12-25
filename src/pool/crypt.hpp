#pragma once

/* What keeps a Pool's content from those who only carry it (the wiki's protocol/pools, "Encryption"). Members hold the Pool's
 * keys; a dedicated node holds none. */

#include "pool/event.hpp"

namespace puddle::pool {

/* A key's name, safe to show: 64 hex. */
std::string key_id(const Key &k);
bool new_key(Key *k);

/* Sealed under a Pool key, for one place: `context` (no NUL bytes) says where, so it can't be moved. Base64, "" on failure. */
std::string seal_text(const Key &k, const std::string &context, const std::string &plain);
bool open_text(const Key &k, const std::string &context, const std::string &sealed, std::string *plain);
/* The context of an event's sealed content. */
std::string content_context(const std::string &pool, const std::string &log, const std::string &sender, int64_t ts);

/* A Pool key sealed to one member's encryption key (HPKE): base64 of enc and ciphertext. */
std::string box_key(const Key &to, const std::string &pool, const Key &k);
std::string box_info(const std::string &pool, const std::string &kid);
/* `enc` and `ct` (48 bytes) of a box; false if it isn't one. */
bool box_parts(const std::string &box, unsigned char enc[32], unsigned char ct[48]);

} // namespace puddle::pool
