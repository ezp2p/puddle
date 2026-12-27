#ifndef PUDDLE_ACCOUNT_H
#define PUDDLE_ACCOUNT_H

/* The account log (ezp2p/puddle#138; the wiki's protocol/account): what the owner has decided and learned that isn't a chat
 * (friends and their streams, people's profiles, blocks, invites, the access policy, read markers, which profile each place
 * sees, paired devices, calls) kept as a log of small events, one per change, instead of files rewritten whole. Every device
 * of an account will keep the same log, and works out the same state from it by replaying it in one order, whatever order
 * the events reached it in; two devices that change things while apart just add events.
 *
 * Kept in the data folder as "account/<YYYY-MM-DD>.jsonl" (the UTC day of each event's time), one line per event in the shape
 * of a chat log's ({"id","rts","event","sig"}), encrypted like every log (storage/storage.h).
 *
 * The state is a set of records, each named by a kind ("stream", "block", ...) and a key in it, and each a JSON object.
 * An event changes one record:
 *   set    some of its fields (to the values given) and takes others away ("unset"); the record is there from then on
 *   raise  some of its fields, each only to a larger whole number than it holds (read markers never go backwards)
 *   drop   the record, fields and all (a later set makes it again, from nothing)
 *   use    one of the record's uses ("uses": how many there are): taken if one is left, else refused
 * Replay applies every event in order of (ts, id), ts the time it was made and id the SHA-256 of its bytes, so the same
 * events give the same state wherever they are replayed and in whatever order they arrived: for each field the last change
 * wins; of uses, the first ones. Events made here have times that only go forward, so they apply as they are made.
 *
 * A module keeps its records here as it kept them as files: put a record whole, and only what changed goes in the log.
 * Thread-safe. */

#include <stddef.h>
#include <stdint.h>

#include "storage/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_ACCOUNT_DIR "account"
#define PUDDLE_ACCOUNT_SIG_MAX 200

typedef struct puddle_account puddle_account;

/* The account log in the data folder `st` is open on: read (and replayed) the first time it is asked for, and kept with the
 * storage until it is closed. NULL (logged) if it can't be read. */
puddle_account *puddle_account_of(puddle_storage *st);

/* Sign each event made from now on: `sign(user, event, len, out, outlen)` writes a signature (text) and returns 0. The
 * service signs with the identity (events/message.h, domain "puddle-account-v1\n"). Without one, events are unsigned. */
typedef int (*puddle_account_sign_fn)(void *user, const char *event, size_t len, char *out, size_t outlen);
void puddle_account_set_signer(puddle_account *a, puddle_account_sign_fn sign, void *user);

/* A record, as a JSON object (NUL-terminated, the caller frees it). 0, 1 none, -1. */
int puddle_account_get(puddle_account *a, const char *kind, const char *key, char **json, size_t *len);

/* Keep `json` (one JSON object) as the record: its fields that differ are set, those it no longer has are taken away. Nothing
 * is added to the log when nothing changed. 0 or -1 (nothing kept). */
int puddle_account_put(puddle_account *a, const char *kind, const char *key, const char *json, size_t len);

/* Raise `field` of the record to `value` if it holds less (or nothing): 0 or -1. */
int puddle_account_raise(puddle_account *a, const char *kind, const char *key, const char *field, int64_t value);

/* Drop the record: 0 (also if there was none) or -1. */
int puddle_account_remove(puddle_account *a, const char *kind, const char *key);

/* Every record of `kind`, in order of key: `fn(user, key, json, len)`; nonzero stops. 0 or -1. */
typedef int (*puddle_account_fn)(void *user, const char *key, const char *json, size_t len);
int puddle_account_each(puddle_account *a, const char *kind, puddle_account_fn fn, void *user);

/* The whole of `kind` is these `n` records: each kept as puddle_account_put does, and every other record of the kind dropped.
 * For a module that kept the kind as one file. 0 or -1. */
int puddle_account_sync(puddle_account *a, const char *kind, size_t n, const char *const *keys, const char *const *jsons);

/* Take one of the record's uses: 1 taken, 0 none left (or no such record), -1. How many it has had taken: puddle_account_uses. */
int puddle_account_use(puddle_account *a, const char *kind, const char *key);
int puddle_account_uses(puddle_account *a, const char *kind, const char *key);

/* For bringing a data folder over (storage/migrate.h): set every field of `json` at time `ts`, as an event with nothing else
 * in it, so the same record imported twice is the same event, replayed once. 0 or -1. */
int puddle_account_import(puddle_account *a, const char *kind, const char *key, const char *json, size_t len, int64_t ts);

/* ---- copying the log to another of the owner's devices (core/devsync.h) ----
 * The days the log has events for, oldest first: `fn(user, "YYYY-MM-DD", count)`. 0 or -1. */
typedef int (*puddle_account_day_fn)(void *user, const char *day, size_t count);
int puddle_account_days(puddle_account *a, puddle_account_day_fn fn, void *user);

/* The lines of one day, from the `offset`th: `fn(user, event, event_len, sig)`, the event's exact bytes; nonzero stops.
 * 0 or -1. */
typedef int (*puddle_account_line_fn)(void *user, const char *event, size_t len, const char *sig);
int puddle_account_day(puddle_account *a, const char *day, size_t offset, puddle_account_line_fn fn, void *user);

/* Keep events made on another device, exactly as they are; those already here are skipped. The state is replayed with them in
 * their places. How many were new, or -1. */
typedef struct {
    const char *event;
    size_t len;
    const char *sig;
} puddle_account_event;
int puddle_account_merge(puddle_account *a, const puddle_account_event *events, size_t n);

/* For tests: a SHA-256 (hex) of the whole state, and how many events have been applied. */
void puddle_account_digest(puddle_account *a, char out[65]);
uint64_t puddle_account_events(puddle_account *a);

#ifdef __cplusplus
}
#endif
#endif
