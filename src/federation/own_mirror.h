#pragma once

/* What a device keeps as files of its own, mirrored between the owner's devices (the wiki's protocol/own-devices): profiles
 * with their pictures, the Ponds it is in and the Pools.
 *
 * Profiles and memberships go through the account log, a record each ("profile", "pond", "pool"): publish writes what this
 * device has into it, apply makes this device match it, and core/devsync.h notes what the two last agreed on, so a change
 * made here is told from one made elsewhere. Nothing is deleted for being missing: only a record saying the owner deleted
 * or left it (puddle_own_left) takes anything away.
 *
 * A Pool's events and files are copied from the other device as chats are, since it may be their only seeder. */

#include "http/router.h"

#include <functional>
#include <string>

/* Ask the other device: POST `target` with `body`; false if it didn't answer as it should. */
using puddle_own_ask = std::function<bool(const char *target, const std::string &body, std::string &out, bool binary)>;

/* This device's profiles, Ponds and Pools into the account log. No network. The profile a new device was given at its
 * first start gives way to the other device's rather than join them. */
void puddle_own_publish(puddle_ctx *ctx);
/* Make this device's match the account log, asking the other device for pictures, then copy its Pools' events and files.
 */
void puddle_own_apply(puddle_ctx *ctx, const puddle_own_ask &ask);
/* What the index says of this device's Pools: the members "pools":[...] of its object. */
std::string puddle_own_pool_index(puddle_ctx *ctx);
/* Copy the events and files of the Pools `index` lists. `chunks`: how many file chunks may still be fetched. */
void puddle_own_pull_pools(puddle_ctx *ctx, const std::string &index, const puddle_own_ask &ask, int chunks);

extern const puddle_route puddle_own_mirror_routes[];
extern const size_t puddle_own_mirror_routes_count;
