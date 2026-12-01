#ifndef PUDDLE_MIGRATE_H
#define PUDDLE_MIGRATE_H

/* A data folder from before encryption at rest, encrypted in place (the wiki's encryption/at-rest, "Existing installs").
 *
 * Once the Puddle has its history key, on every start, before anything else reads the folder:
 *   1. if "migration.json" says it is done, nothing (one read);
 *   2. what is still in the clear is counted: blobs that should be encrypted and aren't, and chats kept in folders named by
 *      their ids. None: it is marked done;
 *   3. a backup of everything, unless one was made already for this (`backup`; its path is kept in migration.json);
 *   4. the chats moved to their tags' folders (storage/store.h, puddle_store_move_legacy_chats);
 *   5. every blob in the clear encrypted in its place: a log (".jsonl") without an append that never finished, anything
 *      else streamed, so a file of any size fits;
 *   6. marked done.
 * Each step leaves the folder whole whatever stops it (every write is all or nothing, storage/storage.h), and does nothing
 * twice: what is encrypted already, or moved already, is passed over. So a run cut off anywhere carries on at the next start,
 * and until it has, what is still in the clear is read as it is. A Puddle started without its key writes in the clear, so it
 * forgets that it was done (puddle_migrate_unkeyed), and the next start with the key looks again. */

#include <stddef.h>
#include <stdint.h>

#include "storage/storage.h"
#include "storage/store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_MIGRATION_FILE "migration.json"

typedef struct {
    /* Back up everything, before anything is changed; the backup's path into `path`. 0, or -1 with `err` (then nothing is
     * changed, and the next start tries again). NULL: no backup. */
    int (*backup)(void *user, char *path, size_t pathlen, char *err, size_t errlen);
    /* How far it is: `stage` "backup", "chats" (steps) or "encrypt" (bytes), `done` of `total`. Nonzero stops it there, as if the
     * Puddle had stopped (for tests). May be NULL. */
    int (*progress)(void *user, const char *stage, uint64_t done, uint64_t total);
    void *user;
} puddle_migrate_hooks;

/* Encrypt what `st` (keyed) still keeps in the clear, with `store` (open on it) for the chats. 0 done (also with nothing to
 * do), 1 stopped by `progress`, -1 with `err` (what was done stays done). `backup_path`, when not NULL, gets the backup's
 * path ("" if none was needed). */
int puddle_migrate(puddle_storage *st, puddle_store *store, const puddle_migrate_hooks *h, char *backup_path, size_t pathlen,
                   char *err, size_t errlen);

/* Started without the key: what is written now is in the clear, so the next start with it looks again. */
void puddle_migrate_unkeyed(puddle_storage *st);

#ifdef __cplusplus
}
#endif
#endif
