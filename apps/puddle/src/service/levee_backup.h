#ifndef PUDDLE_SERVICE_LEVEE_BACKUP_H
#define PUDDLE_SERVICE_LEVEE_BACKUP_H

/* Backups kept at Levees (the wiki's protocol/lagoon, "Backups"): for each Levee the owner keeps them at (api/levees.h), a
 * backup of this Puddle (core/backup.h, sealed to the recovery phrase) is written and sent once a day, and when asked.
 * What happened last is noted in state/levee-backups.json, this device's own: {node: {"at": ms, "ok": bool}}.
 *
 * And the way back: with nothing but the recovery phrase and the Levee's link, the newest one is fetched and restored. */

#include "core/config.h"
#include "core/context.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start the thread and set ctx->levee_backup. */
void puddle_levee_backup_start(puddle_ctx *ctx);
void puddle_levee_backup_stop(puddle_ctx *ctx);

/* Fetch the newest backup at the Levee `link` names to the file `path`, proving we are its owner with `phrase` alone.
 * 0, or -1 with `err`. */
int puddle_levee_backup_fetch(const char *link, const char *phrase, const char *path, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
