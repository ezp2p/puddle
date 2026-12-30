#include "federation/voiceguard.h"

namespace puddle::voice {

void Guard::enter(const std::string &pool, const pool::Key *key)
{
    std::lock_guard<std::mutex> g(mu_);
    Keys &k = keys_[pool] = Keys();
    if (key)
        k.current = *key, k.kid = pool::key_id(*key);
}

void Guard::key_locked(const std::string &pool, const pool::Key &now_key, int64_t now)
{
    Keys &k = keys_[pool];
    const std::string kid = pool::key_id(now_key);
    if (kid == k.kid)
        return;
    k.before = k.current, k.before_kid = k.kid;
    k.current = now_key, k.kid = kid;
    k.changed = now;
}

void Guard::key(const std::string &pool, const pool::Key &now_key, int64_t now)
{
    std::lock_guard<std::mutex> g(mu_);
    key_locked(pool, now_key, now);
}

bool Guard::open(const std::string &pool, const std::string &context, char kind, const unsigned char *sealed, size_t len, int64_t now,
                 std::string *plain)
{
    const std::string named = pool::voice_kid(sealed, len);
    if (named.empty())
        return false;
    std::lock_guard<std::mutex> g(mu_);
    auto it = keys_.find(pool);
    if (it == keys_.end())
        return false;
    const Keys &k = it->second;
    const pool::Key *key = nullptr;
    if (!k.kid.empty() && k.kid.compare(0, named.size(), named) == 0)
        key = &k.current;
    else if (!k.before_kid.empty() && k.before_kid.compare(0, named.size(), named) == 0 && now - k.changed < OLD_KEY_MS)
        key = &k.before;
    if (!key || !pool::voice_open(*key, context, kind, sealed, len, plain))
        return false;
    /* it is theirs: now, has it been here? The counter and the salt are just before the key's name. */
    const unsigned char *p = sealed + len - pool::VOICE_KID_LEN - pool::VOICE_SALT_LEN - 4;
    const uint32_t counter = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    return fresh(context + "\n" + kind, std::string((const char *)p + 4, pool::VOICE_SALT_LEN), counter);
}

bool Guard::fresh(const std::string &who, const std::string &salt, uint32_t counter)
{
    auto &connections = streams_[who];
    auto it = connections.find(salt);
    if (it == connections.end()) {
        /* a new connection of theirs: what their earlier ones had left to give is done with, and needn't be held */
        for (auto &[other, s] : connections) {
            if (!s.seen.empty())
                s.floor = s.highest == UINT32_MAX ? UINT32_MAX : s.highest + 1;
            s.seen.clear();
        }
        it = connections.emplace(salt, Stream()).first;
    }
    Stream &s = it->second;
    if (counter < s.floor || !s.seen.insert(counter).second)
        return false;
    if (counter > s.highest)
        s.highest = counter;
    if (s.highest >= WINDOW && s.highest - WINDOW + 1 > s.floor) {
        s.floor = s.highest - WINDOW + 1;
        s.seen.erase(s.seen.begin(), s.seen.lower_bound(s.floor));
    }
    return true;
}

} // namespace puddle::voice
