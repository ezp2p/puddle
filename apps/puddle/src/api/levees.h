#ifndef PUDDLE_API_LEVEES_H
#define PUDDLE_API_LEVEES_H

/* The Levees this Puddle has bound for seeding, voice and storage (the wiki's protocol/lagoon). Any number of them; which one
 * relays for us, if any, is core/levee.h's. Which are ours is in the account log (kind "lagoon", by node id, the name from
 * when such a node was a program of its own), so every device of the owner's knows them. */

#include "core/context.h"
#include "pool/peer.hpp"

#include <string>
#include <vector>

namespace puddle::levees {

struct Node {
    std::string id, address;
    pool::Key sign{}, seal{};
    bool store = false; /* we keep backups there */
    bool copy = true;   /* and, with them, a copy of the history as it arrives (service/levee_copy.h) */
    int copy_days = 0;  /* of the last so many days; 0 = all of it */
};

struct Reply {
    int status = 0; /* 0: nobody answered, or what did could not prove it is the Levee */
    bool refused = false;
    std::string body;
};

std::vector<Node> all(puddle_ctx *ctx);

/* One request to `n` under /lagoon/v1/, showing it our longer chain first if it no longer knows us (we changed our keys). */
Reply call(puddle_ctx *ctx, const Node &n, const char *method, const std::string &path, const std::string &body = "");

/* What a link says: a node's ("node", "key", "seal", "code"; or an older lagoon:// link) and/or a relay's join token. */
struct Link {
    bool node = false, join = false;
    Node at;
    std::string code;
};
bool parse_link(const std::string &text, Link *out);

} // namespace puddle::levees

#endif
