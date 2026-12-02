#ifndef PUDDLE_MIGRATE_H
#define PUDDLE_MIGRATE_H

/* The data folder's format ("schema"), and bringing a folder from an older one up to date (the wiki's encryption/at-rest,
 * "Existing installs", and puddle/design/storage, "Format versions").
 *
 * "schema.json", at the top of the data folder and kept in the clear (so a Puddle without its key can read and mark it), says
 *   {"version":1, "detected":0, "backup":"...", "to":2, "step":"encrypt", "clear":true}
 *   version   the format the whole folder is in;
 *   detected  the format it was found in when the file was first written (a folder from before this file, recognised by
 *             detection, below), kept for good;
 *   backup    the backup made before the last upgrade;
 *   to, step  only while upgrading: to which version, and the step it has got to (every step before it is done);
 *   clear     a Puddle started without its key since (it writes in the clear): what is in the clear is encrypted again.
 *
 * Once the Puddle has its history key, on every start, before anything else reads the folder (puddle_migrate):
 *   1. no schema.json: the version is detected (puddle_migrate_detect) and written down, as "version" and "detected";
 *   2. while the version is older than PUDDLE_SCHEMA_VERSION, the upgrade from it: a backup of everything (unless this
 *      upgrade was started already: then "to" says so), then each of its steps, writing down each step as it is begun, and
 *      the new version when the last is done;
 *   3. "clear": the steps that encrypt done again (no backup: nothing is in an older format), and the mark taken off.
 * A step works from a list of what it has to do, made when it begins and kept (encrypted) in "upgrade.todo": each item on it
 * is looked at again before it is done, so what was done already is passed over, and each is all or nothing (storage/
 * storage.h). So whatever stops it (the Puddle killed, the battery gone flat) it carries on at the next start from where it
 * was, losing nothing and doing nothing twice; meanwhile what is still in the clear is read as it is.
 *
 * Versions:
 *   0  before encryption at rest: blobs in the clear, chats in folders named by their ids;
 *   1  everything encrypted but keyring.json, identity chain.jsonl and schema.json; chats in their tags' folders.
 *      From 0: "chats" (each moved to its tag's folder, storage/store.h), "encrypt" (each blob in the clear encrypted in its
 *      place: a log without an append that never finished, anything else streamed, so a file of any size fits).
 *   2  the account log (core/account.h) in place of what state/ held of the owner's (friends, people, blocks, invites, read
 *      markers, settings, devices, profile choices, calls); state/ keeps only what is this device's.
 *      From 1: "account" (each of those, in the account log and then removed: the hooks' import_state, which is
 *      core/account_import.h, run again with the same time if it is stopped).
 *   3  names that would say something replaced by tags (storage.h, puddle_storage_tag): records in state/<collection>/ (group
 *      ids, file ids, Pond DM chats), files and media (their hashes, kind "file"), and Ponds' folders (kind "pond").
 *      From 2: "names" (each moved to its tag's name, one rename or one put at a time; one moved already isn't found again;
 *      the hooks' move_names for those above storage/, the Ponds).
 * A new format adds a version here, its steps in migrate.cpp, and what tells it apart to puddle_migrate_detect. */

#include <stddef.h>
#include <stdint.h>

#include "storage/storage.h"
#include "storage/store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_SCHEMA_FILE "schema.json"
#define PUDDLE_SCHEMA_TODO "upgrade.todo"
#define PUDDLE_SCHEMA_VERSION 3

typedef struct {
    /* Back up everything, before the upgrade to version `to` changes anything; the backup's path into `path`. 0, or -1 with
     * `err` (then nothing is changed, and the next start tries again). NULL: no backup. */
    int (*backup)(void *user, int to, char *path, size_t pathlen, char *err, size_t errlen);
    /* How far it is: `stage` "backup", or a step: "chats" (chats) or "encrypt" (bytes); `done` of `total`. Nonzero stops it there, as if the
     * Puddle had stopped (for tests). May be NULL. */
    int (*progress)(void *user, const char *stage, uint64_t done, uint64_t total);
    /* The upgrade to version 2: what state/ held, into the account log, as at time `ts` (puddle_account_import_state,
     * core/account_import.h). `step(ctx, done, total)` after each; nonzero stops. 0, 1 stopped, -1 with `err`. NULL: an
     * upgrade to 2 can't be made (-1). */
    int (*import_state)(void *user, int64_t ts, int (*step)(void *ctx, uint64_t done, uint64_t total), void *ctx, char *err,
                        size_t errlen);
    void *user;
    /* The upgrade to version 3, for what storage/ doesn't name itself (the Ponds' folders, core/ponds.h): how many names are
     * still to move (`count`), and moving them, `step(ctx)` after each (nonzero stops). Move: 0, 1 stopped, -1 with `err`.
     * NULL: there are none. */
    int (*count_names)(void *user);
    int (*move_names)(void *user, int (*step)(void *ctx), void *ctx, char *err, size_t errlen);
} puddle_migrate_hooks;

/* Bring the folder `st` (keyed) is open on up to PUDDLE_SCHEMA_VERSION, with `store` (open on it) for the chats. 0 done
 * (also with nothing to do), 1 stopped by `progress`, -1 with `err` (what was done stays done). `backup_path`, when not NULL,
 * gets the backup's path ("" if none was made for this). */
int puddle_migrate(puddle_storage *st, puddle_store *store, const puddle_migrate_hooks *h, char *backup_path, size_t pathlen,
                   char *err, size_t errlen);

/* The version the folder looks to be in, from what is in it (not schema.json): 0 when anything a version 1 folder encrypts
 * or moves is not; else 1 when state/ has anything the account log replaced (puddle_legacy_state); else 2 when a name a
 * version 3 folder tags isn't (puddle_legacy_names, with the hooks' count_names); else 3 (also an empty folder). -1 with
 * `err` when it can't be read. */
int puddle_migrate_detect(puddle_storage *st, puddle_store *store, char *err, size_t errlen);
int puddle_migrate_detect_with(puddle_storage *st, puddle_store *store, const puddle_migrate_hooks *h, char *err, size_t errlen);

/* Names storage/ tags from version 3 still by what they are (records, files, media): how many. */
size_t puddle_legacy_names(puddle_storage *st);

/* What state/ held in version 1 that the account log holds from version 2 (core/account_import.h): its collections
 * ("state/<name>/<key>.json") and its single documents ("state/<name>"), each list ending in NULL; and how many of them a
 * folder has. */
extern const char *const puddle_legacy_state_collections[];
extern const char *const puddle_legacy_state_documents[];
size_t puddle_legacy_state(puddle_storage *st);

/* The version schema.json says (-1: none, or unreadable), and whether an upgrade is under way (`to`, may be NULL: 0 if not). */
int puddle_migrate_version(puddle_storage *st, int *to);

/* Started without the key: what is written now is in the clear, so schema.json is marked for the next start with it, and a
 * list it could no longer trust is dropped. */
void puddle_migrate_unkeyed(puddle_storage *st);

#ifdef __cplusplus
}
#endif
#endif
