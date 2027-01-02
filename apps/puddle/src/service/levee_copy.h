#ifndef PUDDLE_SERVICE_LEVEE_COPY_H
#define PUDDLE_SERVICE_LEVEE_COPY_H

/* A copy of the history kept at Levees as it arrives (the wiki's protocol/lagoon, "The copy of the history"): for each
 * Levee that keeps the owner's backups and isn't told otherwise (api/levees.h), everything another of the owner's devices
 * could ask this one for (federation/own.h) is put there, encrypted under a key made from the identity's encryption key, so
 * the Levee reads nothing. All of it, or the last so many days. What other devices put there and this one lacks is taken
 * from it, so devices catch up with one another while they are off.
 *
 * What was put and taken is noted in state/levee-copy-<node>, this device's own; when it was last brought up to date, in
 * state/levee-copies.json: {node: {"at": ms, "ok": bool}}. */

#include "core/context.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start the thread and set ctx->levee_copy. */
void puddle_levee_copy_start(puddle_ctx *ctx);
void puddle_levee_copy_stop(puddle_ctx *ctx);

#ifdef __cplusplus
}

#include <puddle_proto.h>
#include <string>

/* The copy's sealing: a blob under `key` (puddle_identity_copy_key), "" if it can't be made; and its opening. */
std::string puddle_copy_seal(const unsigned char key[PP_HISTORY_KEY_LEN], const std::string &plain);
bool puddle_copy_open(const unsigned char key[PP_HISTORY_KEY_LEN], const std::string &sealed, std::string &plain);
#endif
#endif
