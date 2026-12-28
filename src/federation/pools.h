#ifndef PUDDLE_FEDERATION_POOLS_H
#define PUDDLE_FEDERATION_POOLS_H

/* A Puddle's side of Pools on the wire (the wiki's protocol/pools): the routes other members and pool nodes call
 * (/pool/v1/...), how ours call theirs, and the thread that keeps our Pools up to date. The Pools themselves are
 * pool/peer.hpp, which the owner's routes (api/pools.cpp) use directly. */

#include "http/router.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const puddle_route puddle_pool_routes[];
extern const size_t puddle_pool_routes_count;

/* Read the Pools we are in (ctx->pools, ctx->pool_key). Needs the identity, store and storage. */
void puddle_pools_open(puddle_ctx *ctx);
void puddle_pools_start(puddle_ctx *ctx); /* the thread */
void puddle_pools_stop(puddle_ctx *ctx);
void puddle_pools_close(puddle_ctx *ctx); /* stops it first */

/* The "pool" list a Levee is told (the wiki's puddle/design/levee): the members of Pools we seed, who may then call
 * /pool/v1/ through it and nothing else. JSON objects {"id","chain"} joined by commas, malloc'd; NULL for none. */
char *puddle_pools_callers(puddle_ctx *ctx);

#ifdef __cplusplus
}
#endif
#endif
