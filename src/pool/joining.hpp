#pragma once

/* Joining with a passphrase (the protocol's spec/15): whoever holds a Pool's address and a passphrase gets an invite to it, and
 * a stranger without one learns nothing. SPAKE2 (libpuddle-proto) does the work: nothing sent can be tried against a
 * dictionary, and each attempt is one guess. No I/O: api/ keeps the records, federation/ serves them.
 *
 *   POST /join/v1/start   {"pa", "hint"}       -> {"s", "offers": ["<pb>", ...]}   one per passphrase that may be meant
 *   POST /join/v1/finish  {"s", "proofs": []}  -> {"offer": i, "cb", "invite"}     the invite sealed under the shared key */

#include "pool/event.hpp"

#include <map>
#include <mutex>

namespace puddle::pool {

/* One thing that lets someone in: the owner's passphrase for a Pool, or a code generated to be used once. */
struct JoinRecord {
    std::string pool;
    Key w{};             /* the passphrase as SPAKE2 takes it; the passphrase itself is not kept */
    std::string hint;    /* a code's first group, which says which record is meant; "" for a passphrase */
    int64_t expires = 0; /* ms; 0 never */
    bool once = false;
};

std::string join_record_text(const JoinRecord &r);
bool parse_join_record(const std::string &text, JoinRecord *out);
bool join_password(const std::string &passphrase, Key *w);
std::string join_code();                                   /* "xxxx-xxxx-xxxx": 60 bits, without letters easily misread */
std::string join_hint(const std::string &passphrase);      /* its first group if it looks like one of ours, else "" */

/* The most passphrases one attempt is tried against, on both sides: each is a guess an impostor could make of ours. */
constexpr size_t JOIN_OFFERS = 16;

class JoinServer {
public:
    using Records = std::vector<std::pair<std::string, JoinRecord>>; /* id, record; only those we can invite to now */
    /* "" when there is nothing to offer, or the request is not one. */
    std::string start(const std::string &body, const Records &records, int64_t now_ms);
    /* "" unless a proof is right. `invite` makes the link for the record that was proven ("" if it cannot any more). */
    std::string finish(const std::string &body, int64_t now_ms,
                       const std::function<std::string(const std::string &id, const JoinRecord &r)> &invite);

private:
    struct Offer {
        std::string id;
        JoinRecord record;
        unsigned char ca[32], cb[32], ke[16];
    };
    struct Attempt {
        std::vector<Offer> offers;
        int64_t expires = 0;
    };
    std::mutex mu_;
    std::map<std::string, Attempt> attempts_;
};

class JoinClient {
public:
    ~JoinClient();
    bool begin(const std::string &passphrase, std::string *start_body);
    bool answer(const std::string &start_reply, std::string *finish_body);
    /* The invite link, if whoever answered holds the passphrase too. */
    bool invite(const std::string &finish_reply, std::string *link);

private:
    Key w_{}, x_{};
    std::string pa_;
    struct Offer {
        unsigned char cb[32], ke[16];
    };
    std::vector<Offer> offers_;
};

} // namespace puddle::pool
