#pragma once

/* A Lagoon: a Pool node (the wiki's protocol/pools) and the routes its owner's Puddle manages it with (protocol/lagoon).
 * It holds no Pool key, so it keeps and passes on what it can't read.
 *
 * Kept in the data folder, through Puddle's storage: its own key (a secret), who owns it and the one-time code that lets
 * someone become the owner (records in "lagoon"), and the Pools as pool/ keeps them. Each record has a version, "v": change
 * its shape, raise it, read every older one, and add a folder to tests/fixtures. */

#include "config.h"
#include "voice.h"

#include "core/ratelimit.h"
#include "http/http.h"
#include "http/reqsig.h"
#include "pool/peer.hpp"
#include "storage/store.h"

#include <atomic>
#include <memory>
#include <mutex>

namespace lagoon {

constexpr int64_t RECORD_VERSION = 1;

/* The node's keys, made on the first call: what a Puddle names it by and seals to. */
struct NodeKey {
    std::string id;
    unsigned char seed[32];
    puddle::pool::Key sign{}, seal{}, seal_secret{};
};
bool node_key(puddle_storage *st, NodeKey *out);

struct Owner {
    std::string id, chain; /* id "" while no one */
};
Owner owner(puddle_storage *st);
/* A new one-time code (any before it stops working), and the link that carries it. "" if it could not be kept. */
std::string make_link(puddle_storage *st, const NodeKey &k, const std::string &address);
/* Forget who owns it. The Pools stay until an owner removes them. */
bool release(puddle_storage *st);

class Node {
public:
    /* `store` and `st` outlive it. */
    Node(const Config &cfg, const NodeKey &key, puddle_store *store, puddle_storage *st);
    ~Node();

    /* How many body bytes this request may carry, from its headers alone. */
    size_t body_limit(const puddle_request &req) const;
    /* Check who asks, do it, and write the answer (a whole HTTP response; a long body goes in `big`). */
    size_t respond(const puddle_request &req, const unsigned char *body, size_t len, char *out, size_t cap, int *status,
                   puddle_big *big);
    void tick()
    {
        peer_->tick();
        if (voice_)
            voice_->tick();
    }
    puddle::pool::Peer &peer() { return *peer_; }

private:
    int lagoon(const std::string &path, const std::string &method, const std::string &sender, const std::string &body,
               std::string *out);
    bool pool_key(const std::string &sender, const std::string &kid, unsigned char pub[32]);
    bool claim_key(const std::string &body, const std::string &sender, const std::string &kid, unsigned char pub[32]);
    bool join_key(const std::string &body, const std::string &sender, const std::string &kid, unsigned char pub[32]);
    bool owner_key(const std::string &sender, const std::string &kid, unsigned char pub[32]);
    std::string status();
    void drop(const std::string &pool);

    Config cfg_;
    NodeKey key_;
    puddle_storage *st_;
    struct Net;
    std::unique_ptr<Net> net_;
    std::unique_ptr<puddle::pool::Peer> peer_;
    std::unique_ptr<Voice> voice_; /* NULL while voice is off; goes before peer_ */
    puddle_replay *replay_;
    puddle_bucket *strangers_; /* key chains checked for people not yet known */
    std::mutex owner_mu_;
    std::atomic<uint64_t> received_{ 0 }, sent_{ 0 };
    int64_t started_;
};

} // namespace lagoon
