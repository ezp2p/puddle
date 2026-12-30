#pragma once

/* A Lagoon's voice rooms (the wiki's protocol/pools, "Voice rooms"): members of a Pool that lists it as a voice server join a
 * voice channel here, and it forwards (third_party/protocol's puddle_sfu). The frames are sealed with the Pool's key, which it
 * never holds. Who is in which room is kept in memory only. */

#include "config.h"

#include "pool/peer.hpp"

#include <memory>
#include <string>

namespace lagoon {

class Voice {
public:
    /* `peer` outlives it. NULL from make() when built without voice. */
    static std::unique_ptr<Voice> make(const Config &cfg, puddle::pool::Peer &peer);
    ~Voice();
    /* POST /pool/v1/<pool>/voice/<what> from `member`, a member of the Pool: who, join, state, watch, leave */
    puddle::pool::Answer handle(const std::string &pool, const std::string &member, const std::string &what, const std::string &body);
    void tick(); /* let go of those who may no longer be in their room */

    struct Impl;

private:
    explicit Voice(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace lagoon
