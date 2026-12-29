#pragma once

/* One participant in Pools: a member's Puddle, or a dedicated node. It holds a replica of each Pool it is in, answers other
 * peers (handle) and keeps itself up to date (tick). Thread-safe; no lock is held while calling another peer.
 *
 * How events move (the wiki's protocol/pools):
 *   gossip        a seeder passes each new event it is given to a few other seeders; a member who doesn't seed gives theirs
 *                 to two
 *   anti-entropy  every so often a peer compares summaries with another and pulls the days that differ, several days from
 *                 several seeders at once; what the other lacks it pushes back
 * A member who doesn't seed only ever calls seeders, nodes before Puddles, and is never in the list of who can be called. */

#include "pool/files.hpp"
#include "pool/replica.hpp"
#include "storage/storage.h"

#include <memory>
#include <mutex>
#include <random>

namespace puddle::pool {

/* Calls another peer, signed and sealed. The HTTP status, or 0 if nobody answered (or the answer could not be trusted). */
struct Transport {
    virtual ~Transport() = default;
    virtual int call(const Remote &to, const std::string &method, const std::string &target, const std::string &body,
                     std::string *reply) = 0;
};

struct Options {
    int fanout = 4;            /* seeders a seeder passes a new event to */
    int member_fanout = 2;     /* seeders a member who doesn't seed gives theirs to */
    int sources = 3;           /* seeders pulled from at once */
    int64_t seeder_sync_ms = 15000;
    int64_t member_sync_ms = 5000;
    size_t page_bytes = 192 * 1024;
    bool always_seeds = false; /* a dedicated node */
    bool admin_only = false;   /* a voice server only: keep each Pool's admin log, and no messages or files */
    int64_t files_ms = 2000;   /* between rounds of fetching and pushing files */
    size_t chunks_per_round = 64;
    std::function<int64_t()> now_ms; /* NULL = the clock */
};

struct Answer {
    int status = 404;
    std::string body;
    bool binary = false; /* a chunk of a file, not JSON */
};

/* A message, opened. */
struct Content {
    std::string body, ref;
    std::vector<FileRef> files;
};

class Peer {
public:
    /* `store` and `storage` may be NULL (nothing is kept). All three arguments by reference outlive the peer. */
    Peer(Signer me, Transport &net, puddle_store *store, puddle_storage *storage, Options opt = {});

    /* ---- the owner's ---- */
    /* `founders`: who makes it with us. Each is one, above every Auth Puddle, once they join. The pool id, or "". */
    std::string create(const std::string &name, const std::vector<std::string> &founders = {},
                       const std::string &first_channel = "general");
    /* A link that invites, through this peer (which must be seeding). "" if we are not an Auth Puddle or don't seed. */
    std::string invite(const std::string &pool, int64_t lifetime_ms, int uses);
    bool may_invite(const std::string &pool); /* we seed it and are an Auth Puddle */
    /* Join through the link's seeder. 0, or -1 with why. */
    int join(const std::string &link, std::string *pool, std::string *why);
    /* A node: hold this Pool, listed in it by node.add, finding it through `seeder`. */
    void follow(const std::string &pool, const Remote &seeder);
    void forget(const std::string &pool);
    /* Seed at `address`, or stop (""). */
    bool seed(const std::string &pool, const std::string &address);
    void refresh_seeding_address(const std::string &address);
    bool message(const std::string &pool, const std::string &channel, const std::string &body, const std::string &ref,
                 std::string *id = nullptr, const std::vector<FileRef> &files = {});
    bool redact(const std::string &pool, const std::string &channel, const std::string &message_id);
    /* An admin event of `type` with these fields ("" or ,"k":v...). False if we may not, or it did not take. */
    bool act(const std::string &pool, const std::string &type, const std::string &fields);
    bool add_channel(const std::string &pool, const std::string &name);

    /* ---- voice rooms (the wiki's protocol/pools, "Voice rooms") ---- */
    /* A voice channel, on whichever server `choice` allows ("" any, "AU", "AU-WA", or a server's id). */
    bool add_voice_channel(const std::string &pool, const std::string &name, const std::string &choice);
    bool set_channel_voice(const std::string &pool, const std::string &channel, const std::string &choice);
    /* List a voice server, or a new address or location of one. Who may: as for add_node(). */
    bool add_voice_server(const std::string &pool, const Key &sign, const Key &seal, const std::string &address,
                          const std::string &location);
    bool remove_voice_server(const std::string &pool, const std::string &server);
    /* The servers `channel` may be on, in the order every member asks them: the same for all who see the same list. */
    std::vector<VoiceServer> voice_servers(const std::string &pool, const std::string &channel);
    /* Ask one: POST /pool/v1/<pool>/voice/<what>. The HTTP status, 0 if nobody answered. */
    int voice_call(const std::string &pool, const std::string &server, const std::string &what, const std::string &body,
                   std::string *reply);
    /* As that server: may `member` be in `channel`'s room here? */
    bool voice_admits(const std::string &pool, const std::string &channel, const std::string &member);
    /* The newest Pool key we hold, to seal what we say with; and one by the start of its id, to open what we hear. */
    bool voice_key(const std::string &pool, Key *out);
    bool voice_key_named(const std::string &pool, const std::string &kid_start, Key *out);
    /* A voice server says what carries the rooms: what follows "/pool/v1/<pool>/voice/", from a member. Called with no lock
     * held. Set before the first request. */
    using VoiceHandler = std::function<Answer(const std::string &pool, const std::string &member, const std::string &what,
                                              const std::string &body)>;
    void serve_voice(VoiceHandler handler) { voice_ = std::move(handler); }
    /* The Pool's name (`channel` "") or a channel's. */
    bool rename(const std::string &pool, const std::string &channel, const std::string &name);
    /* A founder makes another, a member already or not yet. There is no taking it back. */
    bool add_founder(const std::string &pool, const std::string &who);
    bool add_node(const std::string &pool, const Key &sign, const Key &seal, const std::string &address);
    /* Take one out: any Auth Puddle, or whoever added it. */
    bool remove_node(const std::string &pool, const std::string &node);
    /* May we add one? A founder may, and any member while the founders let them. */
    bool may_add_node(const std::string &pool);
    bool allow_lagoons(const std::string &pool, bool on); /* a founder's to set */

    /* ---- reading: what is sealed can be read by those who hold the key it names ---- */
    bool read(const std::string &pool, const Event &message, Content *out);
    std::string name(const std::string &pool, const Sealed &sealed); /* "" if we can't */

    /* ---- files ---- */
    /* Seal a file, to send with message(). */
    bool add_file(const std::string &pool, const std::function<long(void *, size_t)> &read, FileRef *out);
    /* Fetch this one, whatever we keep of the rest. */
    bool want_file(const std::string &pool, const std::string &blob);
    bool have_file(const std::string &pool, const std::string &blob);
    /* Keep every file of this Pool: Auth Puddles and nodes do unless told not to, others only if told to. */
    bool keeps_files(const std::string &pool);
    void keep_files(const std::string &pool, bool on);

    /* ---- the owner's other devices (federation/own_mirror.h) ---- */
    /* What another of them needs to hold this Pool too: its keys, the seeders we were told of, what we keep of its files.
     * The same for the same contents. "" if we have none by that id. */
    std::string export_record(const std::string &pool);
    /* Take that in: the Pool is made if we lack it, and what is already held is added to, never taken away. */
    bool adopt(const std::string &pool, const std::string &record);
    /* Events the other device holds, as it lists them. How many were new. */
    size_t copied(const std::string &pool, const std::vector<std::string> &items);

    std::vector<std::string> pools();
    const std::string &self() const { return me_.id; }
    /* Our key was rolled: sign with `pub` from now on, and tell every Pool's seeders, proven by the new chain. */
    void rolled(const Key &pub);
    /* Look at a Pool under the lock. False if we have none by that id. */
    bool with(const std::string &pool, const std::function<void(Replica &)> &fn);

    /* ---- other peers' ---- */
    /* Is `sender` someone of a Pool we hold, asking with their current key? (Before the request is read.) */
    bool knows(const std::string &sender, const std::string &kid, Key *key);
    /* Who may call us about a Pool we seed: its members and founders-to-be we know a chain for, id -> chain. For a Levee to
     * let them in (service/levee.cpp); not ourselves. */
    std::map<std::string, std::string> callers();
    /* The same for the pool nodes of those Pools, which have a key and no chain: id -> key. */
    std::map<std::string, Key> node_callers();
    /* A request under /pool/v1/, already authenticated as `sender`: `path` is what follows "/pool/v1/". */
    Answer handle(const std::string &sender, const std::string &method, const std::string &path, const std::string &body);

    /* ---- keeping up ---- */
    void tick();                        /* send what is queued; sync the Pools that are due */
    void sync(const std::string &pool); /* now */

private:
    struct Held {
        std::unique_ptr<Replica> replica;
        std::vector<Remote> boot; /* seeders we were told of before we knew the Pool's */
        std::map<std::string, std::set<std::string>> queue; /* seeder id -> event ids to push */
        std::string attached;                               /* the seeder a member who doesn't seed is with */
        int64_t next_sync = 0, next_files = 0;
        std::map<std::string, Key> keys; /* the Pool keys we hold, by id */
        int keep = -1;                   /* files: all (1), as asked for (0), or whichever our place calls for (-1) */
        std::set<std::string> want;      /* files asked for */
        std::set<std::string> give;      /* files of ours no seeder is known to have */
    };
    int64_t now();
    /* now, but later than the last one given and than `after`: what is done having seen something sorts after it, however
     * far apart two computers' clocks are */
    int64_t stamp(int64_t after = 0);
    bool seeding(Held &h);
    std::vector<Remote> peers_of(Held &h);
    bool publish(Held &h, const std::string &log, const std::string &type, const std::string &fields, int64_t ts,
                 std::string *id);
    void spread(Held &h, const std::string &event_id, const std::string &from);
    Took take(Held &h, const std::string &text, const std::string &sig, std::vector<std::string> *added);
    void gossip(Held &h, const std::vector<std::string> &added, const std::string &from);
    size_t take_all(Held &h, const std::vector<std::string> &items, const std::string &from, bool pass_on,
                    std::vector<std::string> *damaged = nullptr); /* the ids of those that don't check out */
    void flush(const std::string &pool);
    bool pull_day(const std::string &pool, const Remote &from, const std::string &log, int64_t day);
    void save(const std::string &pool);
    bool auth(Held &h);
    bool keeps(Held &h);
    void learn_keys(const std::string &pool, Held &h); /* from what was sealed to us, and the keys before */
    const Key *writing_key(Held &h, std::string *kid);
    void maintain(const std::string &pool); /* an Auth Puddle: a new key when someone has gone, the key to who lacks it */
    void files_round(const std::string &pool);
    Held *held(const std::string &pool);
    bool new_channel(const std::string &pool, const std::string &name, const std::string &more);

    Signer me_;
    Transport &net_;
    puddle_store *store_;
    puddle_storage *storage_;
    Options opt_;
    std::recursive_mutex mu_;
    std::map<std::string, Held> pools_;
    VoiceHandler voice_;
    std::map<std::string, std::set<std::string>> sealing_; /* pool -> files sealed and not yet sent */
    std::mt19937 rng_;
    int64_t last_ts_ = 0;
};

} // namespace puddle::pool
