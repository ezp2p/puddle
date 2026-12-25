#pragma once

/* One Pool as one peer holds it: the admin log and the channel logs, and the state worked out from them. The same events give
 * the same state and the same summaries on every peer, whatever order they came in. Not thread-safe: peer.cpp locks. */

#include "pool/event.hpp"
#include "storage/store.h"

#include <map>
#include <set>

namespace puddle::pool {

struct Member {
    bool in = false, auth = false, banned = false;
    std::string address; /* where they seed; "" while they don't */
    std::vector<std::pair<int64_t, int64_t>> spans; /* when they were in: [from, to) */
};

struct State {
    std::string name, creator;
    std::map<std::string, Member> members;
    std::map<std::string, std::string> channels; /* id -> name; deleted ones are not here */
    std::map<std::string, Remote> nodes;
};

enum class Took { New, Had, Later, Refused }; /* Later: it needs an event we don't have yet */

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

private:
    struct Keys {
        std::vector<Key> all;
        Key encryption{};
        uint64_t seq = 0;
        std::string chain;
    };
    Took judge(Event &e);
    bool learn(const std::string &member, const std::string &chain);
    void fold();
    bool servable(const Event &e);

    std::string pool_;
    puddle_store *store_;
    std::map<std::string, Event> events_;
    std::map<std::string, std::set<std::pair<int64_t, std::string>>> logs_; /* log -> (ts, id), in order */
    std::map<std::string, Keys> keys_;
    std::set<std::string> channels_seen_;
    std::map<std::string, std::vector<std::string>> taken_back_; /* message id -> who sent a redact naming it */
    State state_;
    std::map<std::string, std::vector<Day>> days_; /* worked out once, until anything is added */
    bool dirty_ = true;
};

} // namespace puddle::pool
