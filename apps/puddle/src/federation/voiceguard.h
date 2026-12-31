/* What a listener in a Pool's voice room takes (the wiki's protocol/pools, "Voice rooms"). The voice server can't read or
 * make a frame, but it can keep one and send it again, and someone removed still holds the old Pool key. So: only the
 * room's key, the one before it for a moment after it changes, and no frame twice. */
#ifndef PUDDLE_VOICEGUARD_H
#define PUDDLE_VOICEGUARD_H

#include "pool/crypt.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>

namespace puddle::voice {

class Guard {
public:
    /* How long after we move to a new key frames under the one before are still taken: others get it at different times */
    static constexpr int64_t OLD_KEY_MS = 15000;
    /* How far behind the newest of its stream a late frame may come. A sender's sound, camera and screen share one counter,
     * so this is some seconds of all three. */
    static constexpr uint32_t WINDOW = 4096;

    /* A connection to a room of `pool` begins, with `key` its key now ("" if we hold none: nothing is taken) */
    void enter(const std::string &pool, const pool::Key *key);
    /* The Pool's key as it is now. Say it whenever it is looked up, so that the old one's time starts when it changed. */
    void key(const std::string &pool, const pool::Key &now_key, int64_t now);
    /* Open a sealed frame of `sender`'s. False if it isn't to be played: it doesn't open under a key we take, or this
     * frame was here before. `context` is pool::voice_context's. */
    bool open(const std::string &pool, const std::string &context, char kind, const unsigned char *sealed, size_t len, int64_t now,
              std::string *plain);

private:
    struct Keys {
        pool::Key current{}, before{};
        std::string kid, before_kid; /* "" for none */
        int64_t changed = 0;
    };
    /* One connection of one sender, one kind of media */
    struct Stream {
        uint32_t highest = 0, floor = 0; /* below `floor`, nothing is taken */
        std::set<uint32_t> seen;         /* at or above it */
    };
    void key_locked(const std::string &pool, const pool::Key &now_key, int64_t now);
    bool fresh(const std::string &who, const std::string &salt, uint32_t counter);

    std::mutex mu_;
    std::map<std::string, Keys> keys_; /* by Pool */
    /* By context and kind, then by salt. Kept while the Puddle runs: what it has heard can't be played to it again. */
    std::map<std::string, std::map<std::string, Stream>> streams_;
};

} // namespace puddle::voice

#endif
