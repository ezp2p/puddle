#ifndef PUDDLE_OWN_H
#define PUDDLE_OWN_H

/* The owner's devices copying from one another (the wiki's protocol/own-devices; core/devsync.h). Requests are signed with the
 * identity they share and sealed to its own key (PUDDLE_AUTH_SELF), so only a device of the same person can ask, and whatever
 * carries them reads nothing.
 *
 *   POST /stream/v1/own/index   {"device","history","since"} -> what this device has: account days, chat days, its Levee
 *   POST /stream/v1/own/events  {"chat","day","offset"}      -> one page of a day's events ("chat": "" for the account log)
 *
 *   POST /stream/v1/own/group  {"id"}                         -> a group's record
 *   POST /stream/v1/own/files  {}                             -> the files there that a message carries
 *   POST /stream/v1/own/file   {"id"}                         -> its size and chunk hashes
 *   POST /stream/v1/own/chunk  {"id","chunk"}                 -> one chunk's bytes
 *
 * Copied: the account log (friends, blocks, invites, read markers, ...), direct chats, groups and the files they carry.
 * Profiles with their pictures, the Ponds and the Pools come over too (federation/own_mirror.h). Not yet: Pond DMs. */

#include "http/router.h"

#ifdef __cplusplus
#include "federation/own_mirror.h" /* puddle_own_ask */
#endif

#ifdef __cplusplus
extern "C" {
#endif

extern const puddle_route puddle_own_routes[];
extern const size_t puddle_own_routes_count;

/* Make this device another of the owner's: ask the Puddle at `address` (which holds the same identity) and take over its
 * Levee. 0, or -1 with a sentence in `err`. Run with the Puddle stopped. */
int puddle_own_link(puddle_ctx *ctx, const char *address, char *err, size_t errlen);

/* The app, having just been given the identity (federation/join.h): copy from the Puddle at `address` once this one runs,
 * which puddle_own_tick does. Kept beside the identity until it is done. 0 or -1. */
int puddle_own_link_later(const puddle_config *cfg, const char *address);
int puddle_own_link_waiting(const puddle_ctx *ctx);

/* Pull what we lack from the device that answers at `address`. How many events were new, or -1 (nobody answered, or it
 * refused). */
int puddle_own_pull(puddle_ctx *ctx, const char *address);

#ifdef __cplusplus
} /* extern "C" */

/* What this Puddle would answer another of its owner's devices: `target` is one of the routes above (or own_mirror's). The
 * status, with a 200's body in `out`. What a copy at a Levee is made of (service/levee_copy.h). */
int puddle_own_serve(puddle_ctx *ctx, const char *target, const std::string &body, std::string &out);

/* Pull what we lack from whatever answers `ask` as another device would. `chunks`: how many file chunks may be fetched. How
 * many events were new, or -1 (it gave no index). */
int puddle_own_pull_from(puddle_ctx *ctx, const puddle_own_ask &ask, int chunks);

extern "C" {
#endif

/* Does the account log know of another device of ours? */
int puddle_own_others(const puddle_ctx *ctx);

/* From the Puddle's loop, about once a minute: if we have other devices and a Levee, pull through it. */
void puddle_own_tick(puddle_ctx *ctx);

#ifdef __cplusplus
}
#endif
#endif
