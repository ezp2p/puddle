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

/* A voice room's frames, sealed so that the server forwarding them can't hear (the wiki's protocol/pools, "Voice rooms"):
 * ciphertext, tag (16), counter (4), salt (8), the start of the Pool key's id (8). The frame key is HKDF of the Pool key over
 * who sends, where, and the salt, which a sender makes anew for every connection; the counter never repeats under it. `kind`:
 * 'a' voice, 'c' camera, 's' screen. */
constexpr size_t VOICE_SALT_LEN = 8, VOICE_KID_LEN = 8, VOICE_OVERHEAD = 16 + 4 + VOICE_SALT_LEN + VOICE_KID_LEN;
std::string voice_context(const std::string &pool, const std::string &channel, const std::string &sender);
std::string voice_seal(const Key &k, const std::string &context, const unsigned char salt[VOICE_SALT_LEN], uint32_t counter,
                       char kind, const unsigned char *data, size_t len); /* "" on failure */
/* The start of the id of the key `sealed` was sealed under, as the hex key_id() begins with; "" if it is too short. */
std::string voice_kid(const unsigned char *sealed, size_t len);
bool voice_open(const Key &k, const std::string &context, char kind, const unsigned char *sealed, size_t len, std::string *out);

/* A sealed video frame as an H.264 access unit of one unit, so that it is cut into packets and put together as any other:
 * a start code, a unit type that says whether a decoder can start here (the forwarder looks), the sealed bytes with no start
 * code among them, and a last byte that isn't zero. */
std::string voice_video_wrap(const std::string &sealed, bool key_frame);
bool voice_video_unwrap(const unsigned char *unit, size_t len, std::string *sealed);
/* Can a decoder start at this access unit (before sealing)? */
bool h264_key_frame(const unsigned char *au, size_t len);

} // namespace puddle::pool
