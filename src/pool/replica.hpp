#pragma once

/* One Pool as one peer holds it: the admin log and the channel logs, and the state worked out from them. The same events give
 * the same state and the same summaries on every peer, whatever order they came in. Not thread-safe: peer.cpp locks. */

#include "pool/event.hpp"
#include "storage/store.h"

#include <map>
#include <memory>
#include <set>

namespace puddle::pool {

/* Where an Auth Puddle stands among them: the path of appointments that led to it. A founder's is empty, above all others;
 * an appointee is below whoever appointed them. One Auth Puddle acts on another only from above, and on a founder never. */
using Rank = std::vector<uint32_t>;

/* Words sealed under a Pool key (pool/crypt.hpp), and where: what is needed to open them. */
struct Sealed {
    std::string enc, kid, log, sender;
    int64_t ts = 0;
};

/* A Pool key as it was announced: its name, and the keys before it sealed under it. */
struct Epoch {
    std::string event, kid;
    std::vector<std::pair<std::string, std::string>> prev; /* (kid, sealed under this key) */
    std::string sender;
    int64_t ts = 0;
};

/* A Pool key sealed to one member. */
struct Grant {
    std::string kid, member, box;
    int64_t seq = 0; /* of the member's chain: which encryption key the box is to */
};

struct Member {
    bool in = false, auth = false, banned = false;
    bool founder = false; /* one of those the Pool was made by: an Auth Puddle no one can touch, while they stay */
    Rank rank;    /* while auth */
    Rank ban_rank; /* who banned them: only one as high lifts it */
    std::string holds;   /* the id of the Pool key the link they joined with carried */
    std::string address; /* where they seed; "" while they don't */
    std::vector<std::pair<int64_t, int64_t>> spans; /* when they were in: [from, to) */
};

struct State {
    std::string creator;
    std::set<std::string> founders; /* the creator and those a founder has added, joined yet or not */
    Sealed name;
    std::map<std::string, Member> members;
    std::map<std::string, Sealed> channels; /* id -> name; deleted ones are not here */
    bool members_lagoons = false; /* founders let any member add a seed node (lagoons.allow); if not, only founders do */
    /* The seed nodes that count: whoever added each is still in, and may. */
    std::map<std::string, Remote> nodes;
    std::map<std::string, std::string> node_by; /* node id -> who added it */
    /* Voice rooms: which channels are one and which server each asks for, and the servers that count, as nodes do. */
    std::map<std::string, std::string> voice_channels; /* channel id -> choice (pool/event.hpp, voice_matches) */
    std::map<std::string, VoiceServer> voice;          /* server id -> server */
    std::map<std::string, std::string> voice_by;       /* server id -> who added it */
    std::vector<Epoch> keys; /* oldest first: the last is the one to write with */
    std::vector<Grant> grants;
    bool stale_key = false; /* someone has gone who knows the current key */
};

enum class Took { New, Had, Later, Refused }; /* Later: it needs an event we don't have yet */

/* A file a message that is passed on carries. */
struct BlobRef {
    std::string sender;
    int64_t size = 0;
};

struct Day {
    int64_t day;
    size_t n;
    std::string hash;
};

class Replica {
public:
    /* `store` (may be NULL: memory only) outlives the replica. What it holds of this Pool is read now. */
    Replica(std::string pool, puddle_store *store);

    const std::string &id() const { return pool_; }
    Took add(const std::string &text, const std::string &sig);
    const State &state();
    int64_t latest_admin() const; /* the newest admin event's time, 0 if none */
    bool has(const std::string &event_id) const { return events_.count(event_id) != 0; }
    const Event *event(const std::string &event_id) const;

    /* May `id` (a member, or a node) be served? */
    bool welcome(const std::string &id);
    /* The signing keys `id` answers and asks with: the current one. False if not someone of this Pool. */
    bool current_key(const std::string &id, Key *out);
    /* The seeders other than `self`, nodes first. */
    std::vector<Remote> seeders(const std::string &self);
    bool seeder(const std::string &id, Remote *out);

    /* What is passed on: every admin event, and in a channel the messages of those who were members when they wrote, not
     * taken back since. So peers holding the same events agree, and a deleted message goes no further. */
    std::vector<const Event *> log(const std::string &log_id);
    std::vector<std::string> logs(); /* the admin log first */
    std::vector<Day> days(const std::string &log_id);
    std::string log_hash(const std::string &log_id);
    std::vector<const Event *> day(const std::string &log_id, int64_t day);

    std::string current_chain(const std::string &member) const;
    /* The newest admin events nothing has followed yet: what the next one says it has seen. */
    std::vector<std::string> heads();
    /* A member's current encryption key, and their chain's length. */
    bool encryption_key(const std::string &member, Key *out, int64_t *seq) const;
    /* The files of the messages passed on, by blob id. */
    const std::map<std::string, BlobRef> &blobs();

private:
    struct Keys {
        std::vector<Key> all;
        Key encryption{};
        uint64_t seq = 0;
        std::string chain;
    };
    struct Standing { /* who the admin events up to one of them had made members, and Auth Puddles */
        std::set<std::string> joined, admin;
    };
    std::shared_ptr<const Standing> standing(const Event &e) const;
    Took judge(Event &e);
    bool learn(const std::string &member, const std::string &chain);
    void fold();
    std::set<std::string> ancestors(const std::string &event_id) const;
    bool servable(const Event &e);
    bool replaced(const Event &e) const; /* signed with a key its sender has since replaced, and not listed */

    std::string pool_;
    puddle_store *store_;
    std::map<std::string, Event> events_;
    std::map<std::string, std::set<std::pair<int64_t, std::string>>> logs_; /* log -> (ts, id), in order */
    std::map<std::string, Keys> keys_;
    std::map<std::string, std::shared_ptr<const Standing>> standing_; /* admin event -> what stood once it had happened */
    std::set<std::string> channels_seen_;
    std::map<std::string, int> old_keys_; /* member -> keys before this one in their chain are replaced */
    std::set<std::string> listed_;        /* member id + event id: signed with a replaced key, and theirs */
    std::map<std::string, std::vector<std::string>> taken_back_; /* message id -> who sent a redact naming it */
    std::set<std::string> heads_;
    std::map<std::string, BlobRef> blobs_;
    bool blobs_known_ = false;
    State state_;
    std::map<std::string, std::vector<Day>> days_; /* worked out once, until anything is added */
    bool dirty_ = true;
};

} // namespace puddle::pool
