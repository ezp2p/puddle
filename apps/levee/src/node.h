#pragma once

/* What a Levee does besides relaying, each only if its operator offers it (`roles` in levee.yaml):
 *
 *   seed   a Pool node (the wiki's protocol/pools): it keeps a Pool's content and passes it on. It holds no Pool key, so it
 *          keeps and passes on what it can't read.
 *   voice  it carries a Pool's voice rooms
 *   store  it keeps its owner's Puddle backups, sealed to their recovery phrase (core/backup.h): it can't open them
 *
 * One Puddle owns it and manages it with /lagoon/v1/ (protocol/lagoon; the name is from when this was a program of its own,
 * and is what Puddles and links out there already say). Kept in <data_dir>/node through Puddle's storage: its own key (a
 * secret), who owns it and the one-time code that lets someone become the owner (records in "lagoon"), the Pools as pool/
 * keeps them, and backups/. Each record has a version, "v": change its shape, raise it, read every older one, and add a
 * folder to tests/fixtures. */

#include "config.h"
#include "voice.h"

#include "base/ratelimit.h"
#include "http/verify.h"
#include "pool/peer.hpp"
#include "storage/store.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace levee::node {

/* A request as it came over HTTPS. `target` is the path and query exactly as sent: what signatures cover. */
struct Request {
    std::string method, path, target, signature, seal, body;
};

struct Answer {
    int status = 404;
    std::string type; /* of `body`; "" for the plain 404 */
    std::string receipt;
    std::string body;
};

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
/* Forget who owns it. The Pools stay until an owner removes them. */
bool release(puddle_storage *st);

class Node {
public:
    /* `store` and `st` outlive it. `dir` is where `st` keeps its files. */
    Node(const Config &cfg, const std::string &dir, const NodeKey &key, puddle_store *store, puddle_storage *st);
    ~Node();

    /* Is this for us, rather than for the Puddle we may also be relaying for? Ours are /lagoon/v1/, and a /pool/v1/
     * request sealed to our key (a Pool the Puddle itself seeds has requests sealed to the Puddle's). */
    bool mine(const Request &req) const;
    /* Check who asks, do it, and answer. */
    Answer respond(const Request &req);
    /* How the owner gets a link to have us relay for them, when the operator offers that; "" if it can't be made. */
    void set_relay_link(std::function<std::string()> f) { relay_link_ = std::move(f); }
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
    bool opens(const Request &req, const puddle_reqsig &claimed) const;
    bool pool_key(const std::string &sender, const std::string &kid, unsigned char pub[32]);
    bool claim_key(const std::string &body, const std::string &sender, const std::string &kid, unsigned char pub[32]);
    bool join_key(const std::string &body, const std::string &sender, const std::string &kid, unsigned char pub[32]);
    bool recovery_key(const std::string &kid, unsigned char pub[32]);
    bool owner_key(const std::string &sender, const std::string &kid, unsigned char pub[32]);
    std::string status();
    /* the backups (store role); `readonly` for someone proving only that they hold the owner's newest key */
    Answer backups(const Request &req, const std::string &what, bool readonly);
    /* the copy of the owner's history, objects we can't read (store role) */
    Answer copy(const Request &req, const std::string &what);
    void drop_backups();
    void drop(const std::string &pool);

    Config cfg_;
    std::string dir_;
    std::function<std::string()> relay_link_;
    std::mutex backups_mu_;
    std::atomic<uint64_t> copy_changes_{ 0 }; /* puts and deletes in the copy, so a Puddle only lists it when there are some */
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

/* The folder a node keeps, opened. */
struct Home {
    puddle_storage *st = nullptr;
    puddle_store *store = nullptr; /* only for the one that serves (leveed): it takes the folder for itself */
    NodeKey key;
    std::string dir;
    bool open(const std::string &data_dir, std::string &err, bool serve = false); /* <data_dir>/node, made if need be */
    ~Home();
};

/* "levee://<address>?node=..&key=..&seal=.." and, with `code`, "&code=..": what a Puddle binds it with */
std::string node_link(const NodeKey &k, const std::string &address, const std::string &code);
/* A new one-time code (any before it stops working). "" if it could not be kept. */
std::string make_code(puddle_storage *st);
/* The code waiting to be used, or a new one: what a start prints stays the same until someone uses it. */
std::string open_code(puddle_storage *st);

} // namespace levee::node
