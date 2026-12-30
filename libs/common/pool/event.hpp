#pragma once

/* A Pool's signed events, invites and links (the wiki's protocol/pools).
 *
 * pool/ is the part of a Puddle that a dedicated pool node needs too: it knows nothing of the owner, of streams or of HTTP.
 * Whoever uses it gives it a signer, somewhere to keep what it holds, and a way to call another peer (peer.hpp). */

#include <puddle_proto.h>

#include <array>
#include <functional>
#include <string>
#include <vector>

namespace puddle::pool {

constexpr size_t EVENT_MAX = 32 * 1024;
constexpr size_t NAME_MAX_BYTES = 400;
constexpr size_t BODY_MAX_BYTES = 16000;
constexpr size_t SEEN_MAX = 64;    /* admin events one admin event says it follows */
constexpr size_t GRANT_MAX = 100;  /* members one key.grant seals a key to */
constexpr size_t PREV_MAX = 100;   /* older keys one key.new seals */
constexpr size_t SEALED_MAX = 300; /* messages one member.sealed lists */
constexpr size_t FILES_MAX = 10;   /* a message's */
constexpr int64_t FILE_MAX = 2LL << 30; /* bytes of one file, sealed */

using Key = std::array<unsigned char, 32>;

/* Who is speaking: a member (their user id and current identity key) or a node (its node id and key). */
struct Signer {
    std::string id;
    Key pub{};
    std::function<bool(const std::string &data, unsigned char sig[64])> sign;
    /* a member's key chain, sent with what needs it; empty for a node */
    std::function<std::string()> chain;
    /* Open a key sealed to our encryption key (HPKE with `info`); unset for a node, which holds no Pool keys. */
    std::function<bool(const std::string &info, const unsigned char enc[32], const unsigned char ct[48], Key *out)> unseal;
};

std::string json_str(const std::string &s);                                  /* quoted and escaped */
bool json_get(const std::string &obj, const char *key, std::string *out);    /* a string member */
bool json_get_int(const std::string &obj, const char *key, int64_t *out);
bool json_get_raw(const std::string &obj, const char *key, std::string *out); /* the member's exact bytes */
std::vector<std::string> json_items(const std::string &array);               /* each element's exact bytes */

std::string b64(const unsigned char *p, size_t n);
bool unb64_key(const std::string &s, Key *out);
std::string sha256_hex(const std::string &s);
std::string random_hex(size_t bytes);

std::string pool_id(const std::string &creator, int64_t ts, const std::string &nonce);
std::string channel_id(const std::string &pool, int64_t ts, const std::string &nonce);
std::string node_id(const Key &pub);

/* "<kid>:<base64>" over `domain` followed by `text`. Empty if it could not be signed. */
extern const char *const EVENT_DOMAIN;
extern const char *const INVITE_DOMAIN;
std::string sign_text(const Signer &s, const char *domain, const std::string &text);
/* Is `sig` over `domain` and `text` by one of `keys`? */
bool verify_text(const std::vector<Key> &keys, const char *domain, const std::string &text, const std::string &sig,
                 int *which = nullptr); /* and which of them */

/* Every signing key a chain has had, oldest first, and the current encryption key. False unless the chain is valid and is
 * `id`'s. */
bool chain_keys(const std::string &chain, const std::string &id, std::vector<Key> *signing, Key *encryption, uint64_t *seq);

struct Event {
    std::string id, log, pool, sender, type, text, sig;
    int64_t ts = 0;
    int key = 0; /* which of its sender's chain's keys signed it, once judged: 0 the first */
    std::vector<std::string> seen; /* an admin event's: those it follows */
    std::string get(const char *key) const
    {
        std::string v;
        json_get(text, key, &v);
        return v;
    }
};

/* The envelope of an event: false if it is not one (the signature is not checked here). */
bool parse_event(const std::string &text, const std::string &sig, Event *out);

/* {"type":..,"chat":log,"pool":..,"sender":..,"ts":..<fields>}; `fields` is "" or starts with a comma. ("chat" is what
 * storage/store.h calls the log an event is in.) */
std::string build_event(const std::string &type, const std::string &pool, const std::string &log, const std::string &sender,
                        int64_t ts, const std::string &fields);

/* A seeder as a link or the Pool's state names it: where it is and what it proves itself with. */
struct Remote {
    std::string id, address;
    Key sign{}, seal{};
    bool node = false;
};

/* A voice server a Pool lists (voice.add): a Lagoon that forwards its voice rooms, and where it says it is. */
struct VoiceServer : Remote {
    std::string location; /* ISO 3166: "AU" or "AU-WA"; "" if it doesn't say */
};

/* A location as a voice server may give it: a country, or a country and a state or region. */
bool location_ok(const std::string &location);
/* May a channel that asks for `choice` be on `server`? "" any, "AU" a country, "AU-WA" a state, or a server's id. */
bool voice_matches(const std::string &choice, const std::string &server, const std::string &location);
/* A choice that means something. */
bool voice_choice_ok(const std::string &choice);

/* pool://<address>?pool=&seed=&key=&k=[&invite=][&c=] ; `invite` is base32 of "<sig>\n<invite json>", `c` the Pool's current
 * key, so a newcomer can read without waiting for an Auth Puddle to be there */
struct Link {
    std::string pool;
    Remote seeder;
    std::string invite, invite_sig; /* both "" in a link for a node, which is listed rather than invited */
    bool has_key = false;
    Key content{};
};
std::string format_link(const Link &l);
bool parse_link(const std::string &text, Link *out);

} // namespace puddle::pool
