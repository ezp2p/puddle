#ifndef PUDDLE_STORAGE_H
#define PUDDLE_STORAGE_H

/* Where the Puddle keeps what it keeps, without saying how: one interface with a driver behind it. core/ decides what
 * its data means and turns it into bytes; storage only keeps the bytes, by name. Nothing outside storage/ builds a path
 * into the data folder (the `data_paths` test checks), so what is kept, and how (encrypted, docs/storage.md), is decided
 * here alone.
 *
 *   blobs    named files of any size, by a path inside the data folder ("identity/keys", "ponds/<id>/1.jsonl"):
 *            replaced whole, appended to, listed, moved, and read from any offset
 *   records  one document per key, in named collections: groups, the outbox, transfers, Pond DMs, and single documents
 *            such as the Levee's (collection "state"). Blobs underneath; once the history key is given, a record is named by
 *            a tag, so its key (a group id, a file id) isn't shown.
 *   secrets  small values only this Puddle may read: the owner token
 *
 * Two drivers:
 *   files    the default: plain files under the data directory, the layout docs/storage.md describes
 *   memory   everything in memory, gone when closed: for tests, which then need no folder
 *
 * The chat logs (storage/store.h), chat files (storage/files.h) and media (storage/media.h) are kept as blobs too, with
 * interfaces of their own. A driver is safe to use from several threads at once.
 *
 * Encryption is above the drivers, the same for both: once the history key is given, blobs are written encrypted (below,
 * "the history key"). */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct puddle_storage puddle_storage;
typedef struct puddle_reader puddle_reader;

/* Records and secrets as files under `data_dir`:
 *   collection "state"   <data_dir>/state/<key>                 (key is the file name: "levee.json")
 *   any other one        <data_dir>/state/<collection>/<tag>    with the history key: the tag (kind "record") of
 *                                                               "<collection>/<key>", holding "<key>\n" and the record
 *                        <data_dir>/state/<collection>/<key>.json   without it (and from before format version 3, still read)
 *   secrets              <data_dir>/state/<name>, readable by the owner only
 * Folders are made as something is kept in them: opening makes nothing. NULL with a message in `err` if `data_dir` is
 * something other than a folder. */
puddle_storage *puddle_storage_open_files(const char *data_dir, char *err, size_t errlen);

/* Everything in memory, gone when closed. */
puddle_storage *puddle_storage_open_memory(void);

void puddle_storage_close(puddle_storage *s);

/* A key is a name: letters, digits, '-', '_' and '.', not starting with '.', at most 128; a collection is names joined by
 * '/' ("pond_dms/out"). Anything else is refused (-1, errno EINVAL), so a key can never reach outside its collection. */

/* Keep `data` under `key`, replacing what was there. All or nothing: after a crash a record is either the old one or
 * the new one. 0 or -1. */
int puddle_record_put(puddle_storage *s, const char *collection, const char *key, const void *data, size_t len);

/* 0 and the record (malloc'd, NUL-terminated past `len`), 1 if there is none, -1 on error. */
int puddle_record_get(puddle_storage *s, const char *collection, const char *key, char **data, size_t *len);

/* 0 (also if there was none) or -1. */
int puddle_record_remove(puddle_storage *s, const char *collection, const char *key);

/* Every record in `collection`, in no particular order. `fn` returns nonzero to stop early. 0, or -1 if the collection
 * could not be read. A record that cannot be read is skipped. */
typedef int (*puddle_record_fn)(void *user, const char *key, const char *data, size_t len);
int puddle_record_each(puddle_storage *s, const char *collection, puddle_record_fn fn, void *user);

/* Records still kept by their keys (`<key>.json`: from before format version 3, or written without the key), in every
 * collection: how many, or -1. Moving them: each put again by its tag (puddle_record_put, which takes the old one away), with
 * `step(ctx)` after each (nonzero stops: 1). 0 done, 1 stopped, -1 (also without the key). One cut short is read once, by its
 * tag, and moved again from its key's file harmlessly. (storage/migrate.h, version 3, "names") */
int puddle_record_legacy_count(puddle_storage *s);
int puddle_record_move_legacy(puddle_storage *s, int (*step)(void *ctx), void *ctx);

/* Secrets: as records, kept where only the owner can read them. */
int puddle_secret_put(puddle_storage *s, const char *name, const void *data, size_t len);
int puddle_secret_get(puddle_storage *s, const char *name, char **data, size_t *len); /* 0, 1 none, -1 */

/* ---- blobs ----
 * A path is names (as above) joined by '/', at most 512 characters: never absolute, never "..", so it can't leave the
 * data folder. A folder is made when something is put in it. Anything else is refused (-1, errno EINVAL). */

/* Keep `data` at `path`, replacing what was there, all or nothing. 0 or -1. */
int puddle_blob_put(puddle_storage *s, const char *path, const void *data, size_t len);

/* 0 and the whole blob (malloc'd, NUL-terminated past `len`), 1 if there is none, -1 on error, also (errno EFBIG) if it is
 * longer than `max` bytes; `max` 0 means 64 MiB. */
int puddle_blob_get(puddle_storage *s, const char *path, size_t max, char **data, size_t *len);

/* Add `data` to the end of `path` (made if missing) and flush it to disk before returning. A failed append leaves the blob
 * as it was. 0 or -1. */
int puddle_blob_append(puddle_storage *s, const char *path, const void *data, size_t len);

/* 1 a blob, 2 a folder, 0 neither (or a path that isn't one). */
int puddle_blob_exists(puddle_storage *s, const char *path);

/* Remove a blob: 0, also if there was none. */
int puddle_blob_remove(puddle_storage *s, const char *path);

/* Remove a folder and everything in it: 0, also if there was none. */
int puddle_blob_remove_all(puddle_storage *s, const char *path);

/* Move a blob or a folder to `to`, which must not exist, in one step (a crash leaves it at one or the other). 0 or -1. */
int puddle_blob_move(puddle_storage *s, const char *from, const char *to);

/* The names in folder `path` ("" for the top of the data folder), each once, in no particular order, with whether it is
 * a folder. `fn` returns nonzero to stop early. 0 (also for a folder that isn't there) or -1. */
typedef int (*puddle_blob_fn)(void *user, const char *name, int is_folder);
int puddle_blob_list(puddle_storage *s, const char *path, puddle_blob_fn fn, void *user);

/* Read a blob from any offset, without loading it whole: for files served in part (`Range`). NULL with errno ENOENT if
 * there is none. What is read is the blob as it was when opened. */
puddle_reader *puddle_blob_open(puddle_storage *s, const char *path);

/* Write a blob a piece at a time, for one too big to hold in memory: nothing is at `path` until it is committed, and then
 * all of it replaces what was there, as puddle_blob_put. Create: NULL on error. Write: 0 or -1. Commit and abort both end
 * the writer; commit: 0, or -1 with nothing changed. */
typedef struct puddle_blob_writer puddle_blob_writer;
puddle_blob_writer *puddle_blob_create(puddle_storage *s, const char *path);
int puddle_blob_write(puddle_blob_writer *w, const void *data, size_t len);
int puddle_blob_commit(puddle_blob_writer *w);
void puddle_blob_abort(puddle_blob_writer *w);

/* How long a blob is (what it holds, not what it takes on disk): its size, or -1 (errno ENOENT if there is none). */
int64_t puddle_blob_size(puddle_storage *s, const char *path);

/* Written and read in place, for a file that arrives a piece at a time in any order (storage/files.h): `offset` a multiple
 * of PUDDLE_BLOB_PIECE. Every piece but the last must be whole multiples of it too, so an encrypted blob written so is laid
 * out as one written whole. A piece not written yet reads as an error, never as zeros. Write: 0 or -1. Read: exactly `len`
 * bytes into `out`: 0, 1 if there is no blob, -1. */
#define PUDDLE_BLOB_PIECE 65536
int puddle_blob_write_at(puddle_storage *s, const char *path, int64_t offset, const void *data, size_t len);
int puddle_blob_read_at(puddle_storage *s, const char *path, int64_t offset, size_t len, void *out);

/* A new blob at `path` (none may be there), a copy of the open file `fd` from its start: in the clear a copy-on-write clone
 * where the file system can (`*cloned` 1), encrypted a copy. 0, or -1 with nothing left at `path`. */
int puddle_blob_put_fd(puddle_storage *s, const char *path, int fd, int *cloned);

/* A blob that is appended to (a log of records ending in newlines), read whole, as puddle_blob_get, but record by record: an
 * encrypted frame that is damaged is left out and logged, and the rest read (never deleted on suspicion). With `trim`, an
 * append that never finished is cut off on disk as well, so the next one lands after whole records: an encrypted blob's last
 * frame cut short, or in one kept in the clear whatever follows its last newline. */
int puddle_blob_get_log(puddle_storage *s, const char *path, size_t max, int trim, char **data, size_t *len);

/* Something kept with the storage for as long as it is open (the account log, core/account.h), one per `slot`: the one there,
 * or, when there is none and `make` is given, `make(s)`, kept (unless NULL) and given to `free_fn` when the storage is closed.
 * Thread-safe; `make` runs under the lock, so it must not ask for another. */
void *puddle_storage_attached(puddle_storage *s, const char *slot, void *(*make)(puddle_storage *s), void (*free_fn)(void *));

/* ---- the trash can (ezp2p/puddle#149) ----
 * Every blob is written to a hidden temporary file (".tmp-...") beside it, renamed over it once whole. One whose writer was
 * killed (a crash, a flat battery) is left behind: nothing is lost (the blob is whole, old or new), but it takes space. They
 * are moved to "trash/" in the data folder, named for where they were ("chats--<tag>--tmp-blob-..."), for the owner to look
 * at and empty; one with the same bytes as a file already in the trash is deleted instead of kept twice. Backups leave the
 * trash out. Run it holding the data folder's lock (storage/store.h), so no Puddle is writing; `older_than_ms` leaves alone
 * a temporary file changed more recently (another process still writing it). The memory driver has none. 0, or -1 (what
 * was moved stays moved). */
#define PUDDLE_TRASH_DIR "trash"
typedef struct {
    uint64_t moved, moved_bytes; /* moved to the trash now */
    uint64_t duplicates;         /* deleted: the trash had them already */
    uint64_t files, bytes;       /* in the trash now, all told */
} puddle_trash_report;
int puddle_storage_trash_leftovers(puddle_storage *s, int64_t older_than_ms, puddle_trash_report *r);
/* A path for a file that is only passing through, such as a backup on its way out: in the trash, which backups leave out.
 * Makes the folder. 0, or -1 if it doesn't fit. Remove the file when done with it. */
int puddle_storage_scratch(const char *data_dir, const char *name, char *out, size_t cap);

/* ---- the history key (the wiki's protocol/storage) ----
 * Once the history key is given, every blob is written encrypted, but the keyring (keyring.json, what unlocks the rest) and
 * the identity's chain (identity/chain.jsonl: public, and how an identity is rebuilt from its recovery phrase), and the
 * folder's format version (schema.json, storage/migrate.h: read before it is unlocked). An encrypted
 * blob can't be read without it (-1, errno EACCES). One kept in the clear (an install from before, or written before it was
 * unlocked) is still read as it is, and appending to it encrypts it first. Give NULL to forget it. */
void puddle_storage_set_history_key(puddle_storage *s, const unsigned char *hk);
int puddle_storage_keyed(const puddle_storage *s); /* 1 or 0 */
/* The history key it has: 0, or -1 if none. (For sealing it again when the identity's keys change, core/keyring.h.) */
int puddle_storage_history_key(const puddle_storage *s, unsigned char out[32]);
/* Encrypt the blobs that should be and aren't yet (an install from before). How many, or -1 (also without the key). */
int puddle_storage_seal_pending(puddle_storage *s);
/* Is the blob at `path` one that should be encrypted, still kept in the clear (an install from before, storage/migrate.h)? An
 * empty one isn't: it holds nothing to hide (the store's lock). 1, 0 (also if there is none), -1. */
int puddle_blob_in_clear(puddle_storage *s, const char *path);
/* The history key of the data folder `data_dir`, once it is unlocked: every files driver opened on that folder from now on, in
 * this process, is given it, so what opens the data folder by its path (puddled's commands, the app) reads it unlocked. One
 * folder at a time; NULL `hk` forgets it. */
void puddle_storage_remember_history_key(const char *data_dir, const unsigned char *hk);
/* The tag that stands for `name` on disk, so the name itself isn't shown. Kinds: "chat" (a chat's folder), "record" (a
 * record, "<collection>/<key>"), "file" (a file's or picture's hash: storage/files.h, storage/media.h), "pond" (a Pond's
 * folder, core/ponds.h). 0, or -1 if there
 * is no history key (then the name is used as it is). */
#define PUDDLE_TAG_LEN 52
int puddle_storage_tag(const puddle_storage *s, const char *kind, const char *name, char out[PUDDLE_TAG_LEN + 1]);

/* ---- readers ---- */

int64_t puddle_reader_size(const puddle_reader *r);
/* Up to `len` bytes from `offset`: how many (0 past the end), or -1. */
int64_t puddle_reader_read(puddle_reader *r, int64_t offset, void *buf, size_t len);
void puddle_reader_close(puddle_reader *r);

/* For the other parts of storage/ (chat files): a reader over an open descriptor, which it closes. NULL if it can't be
 * made (the descriptor is closed then too). */
puddle_reader *puddle_reader_from_fd(int fd);

#ifdef __cplusplus
}
#endif
#endif
