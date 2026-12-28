#ifndef PUDDLE_PONDS_H
#define PUDDLE_PONDS_H

/* The Ponds this Puddle has joined (docs/ponds.md): where each one is, what it has told us (its name, channels and members),
 * how far through its events we are, and the newest messages of each channel. Nothing else of a Pond is kept here: older
 * history is asked of the Pond when the owner scrolls back to it.
 *
 * Kept in ponds/<pond id>/ in the data folder (storage/storage.h), or once there is the history key ponds/<tag>/ (puddle_pond_folder):
 *   pond.json        the Pond as it last told us (the shape of its /info answer), with its address, its certificate, whether
 *                    it signs receipts, and our cursor in its events
 *   members.json     its members
 *   <channel>.jsonl  the newest messages of a channel, oldest first, at most PUDDLE_POND_CACHE
 *
 * Everything a Pond sends is cleaned before it is kept (names, topics, text, profiles), so what is kept is safe to show, and a
 * Pond that sends something malformed changes nothing. Safe to call from several threads. */

#include "storage/storage.h"
#include "base/json.h"
#include "core/identity.h"
#include "core/link.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_POND_CACHE 200  /* messages kept per channel */
#define PUDDLE_POND_TEXT_MAX 4000
#define PUDDLE_POND_FILES_MAX 10   /* files a message carries */
#define PUDDLE_POND_FILE_ID_LEN 64 /* hex, the same id a file has in a Puddle (storage/files.h) */
#define PUDDLE_POND_THUMB_MAX (256 * 1024) /* bytes: the most a picture's thumbnail is (protocol 17) */
#define PUDDLE_POND_PICTURE_MAX (1 << 20) /* the largest picture a Pond keeps (its docs/design.md, "Pictures") */

typedef struct puddle_ponds puddle_ponds;

/* How a member's profile is cleaned before it is kept: puddle_profile_wire_clean, from the layer above (0, or -1 if it is not a
 * profile at all). NULL keeps no profiles. */
typedef int (*puddle_pond_profile_clean)(const char *json, size_t len, char *out, size_t cap, char *notes, size_t notes_cap);

puddle_ponds *puddle_ponds_open(const char *data_dir, puddle_pond_profile_clean clean, char *err, size_t errlen);
/* The same, in `storage`, which must outlive it. */
puddle_ponds *puddle_ponds_open_with(puddle_storage *storage, puddle_pond_profile_clean clean, char *err, size_t errlen);
void puddle_ponds_close(puddle_ponds *p);

/* Every Pond's id (malloc'd; free() it), and how many. 0 or -1. */
int puddle_ponds_ids(puddle_ponds *p, char (**ids)[PUDDLE_USER_ID_LEN + 1], size_t *n);

/* What is needed to talk to a Pond. */
typedef struct {
    char id[PUDDLE_USER_ID_LEN + 1];
    puddle_address address;
    int64_t cursor;  /* the last event applied */
    unsigned char key[32];      /* its signing key: every answer must carry its receipt, by this key */
    unsigned char seal_key[32]; /* its sealing key: every request is sealed to it (the protocol's spec/09) */
} puddle_pond_conn;

/* Where the Pond says it is reached (its /info and `pond` events, feature `addresses`; ezp2p/pond#56), the one to use first.
 * Only a list with a larger `seq` than the last counts, so an older one never comes back. */
#define PUDDLE_POND_ADDRESSES_MAX 8
/* Addresses to try instead of the one in use, in the Pond's order. `better`: only those it puts before the one in use (all of
 * them, when it doesn't name that one). How many (0 also for a Pond we are not in). */
size_t puddle_ponds_other_addresses(puddle_ponds *p, const char *id, int better, puddle_address out[PUDDLE_POND_ADDRESSES_MAX]);
/* The Pond's answer to a request sealed to a key it no longer has (pond#58): {error: "key_changed", keys}. The chain proves
 * itself, whoever carried it: taken if it only adds to the one held. 0 if the Pond has another key now (ask again), or -1. */
int puddle_ponds_key_changed(puddle_ponds *p, const char *id, const char *json, size_t len);
/* It answered there, proven by its key: used from now on. 0 or -1. */
int puddle_ponds_moved(puddle_ponds *p, const char *id, const puddle_address *addr);

/* 0, or -1 if we have not joined `id`. `out` may be NULL, to ask only that. */
int puddle_ponds_conn(puddle_ponds *p, const char *id, puddle_pond_conn *out);

/* A Pond just joined: `info` is its answer (pond.yaml, Info), which must give the sealing key the invite did (`link_key`). Kept
 * under the id it gives, which is copied to `id_out`. Joining one we are in already updates it. 0, or -1 if the answer is
 * malformed or names another key. */
int puddle_ponds_add(puddle_ponds *p, const puddle_address *addr, const unsigned char link_key[32], const char *info, size_t len,
                     char id_out[PUDDLE_USER_ID_LEN + 1]);

/* A fresh /info answer (at start, or after a reset): the Pond and its channels are replaced. The messages of a channel that is
 * gone are forgotten. With `reset`, so is every channel's, since what came between is unknown, and the cursor moves to the
 * Pond's newest; without, it stays, so the events since are still applied. 0 or -1. */
int puddle_ponds_info(puddle_ponds *p, const char *id, const char *info, size_t len, int reset);

/* A /members answer: replaces who is in it. 0 or -1. */
int puddle_ponds_members(puddle_ponds *p, const char *id, const char *json, size_t len);

/* A page of history, newest first as the Pond gives it, for `asked` messages before `before` (0 = the newest). Kept if it is
 * the newest, or joins onto the oldest message held; fewer than asked means it reaches the channel's start. 0 or -1. */
int puddle_ponds_history(puddle_ponds *p, const char *id, int64_t channel, int64_t before, const char *json, size_t len, int asked);

/* A message the owner just sent (the Pond's answer to a send): into the cache now, rather than when its event comes back. */
int puddle_ponds_sent(puddle_ponds *p, const char *id, const char *json, size_t len);

/* A message the owner just edited (the Pond's answer to an edit, protocol 14): in place of what is kept of it now. 0 or -1. */
int puddle_ponds_edited(puddle_ponds *p, const char *id, const char *json, size_t len);
/* A message the owner just deleted: no longer kept. 0 or -1 (no such Pond or channel). */
int puddle_ponds_deleted(puddle_ponds *p, const char *id, int64_t channel, int64_t message);

/* A message's reactions as the Pond said them after the owner reacted ({id, channel, reactions}, protocol 15): kept now. 0 or -1. */
int puddle_ponds_reacted(puddle_ponds *p, const char *id, const char *json, size_t len);
/* The owner has seen a channel: the messages there that mention us are no longer counted (protocol 15). 0, or -1 if unknown. */
int puddle_ponds_seen(puddle_ponds *p, const char *id, int64_t channel);

/* An /events answer. 1 if it says to start again (fetch /info, members and history afresh), 0 applied, -1 malformed. */
int puddle_ponds_events(puddle_ponds *p, const char *id, const char *json, size_t len);

/* Channels whose newest messages are not held yet (just joined, a new channel, after a reset): malloc'd ids; free() them. */
int puddle_ponds_unfilled(puddle_ponds *p, const char *id, int64_t **channels, size_t *n);

/* How we are getting on with it: "connecting", "connected", "unreachable", "removed" (it no longer knows us), "not_proven"
 * (what answered couldn't prove it is the Pond), "locked" (it proved it is the Pond, waiting to be unlocked: pond#60). Shown to the
 * owner. */
void puddle_ponds_set_status(puddle_ponds *p, const char *id, const char *status);

/* 1 while it is "not_proven" or "locked": nothing is sent to it then but the question that tells whether it is the Pond again (pond#59). */
int puddle_ponds_doubted(puddle_ponds *p, const char *id);
int puddle_ponds_locked(puddle_ponds *p, const char *id);

/* A locked Pond's answer to GET /unlock/v1 (the wiki's protocol/unlock), checked: its key, which follows from the ones held,
 * certifies the unlock key, which signs for the fresh key. 0, or -1. */
typedef struct {
    char kid[33];          /* which of the Pond's keys is locked */
    unsigned char key[32]; /* what to seal to */
} puddle_pond_offer;
int puddle_ponds_locked_offer(puddle_ponds *p, const char *id, const char *json, size_t len, puddle_pond_offer *out);
/* The key this Puddle keeps that unlocks the Pond: made for the Pond's key `kid`. Getting it: 0, or -1 if there is none for that
 * key (`kid` NULL: for any). Setting it: for the key the Pond has now; NULL forgets it. 0 or -1. */
int puddle_ponds_unlock_key(puddle_ponds *p, const char *id, const char *kid, unsigned char out[32]);
int puddle_ponds_set_unlock_key(puddle_ponds *p, const char *id, const unsigned char key[32]);

/* The owner checked with the Pond's operator (pond#59): `info` is what the holder of `seal_key` answered. Its keys replace the ones
 * held, whatever they were, if it is the same Pond and says that sealing key. 0 or -1. */
int puddle_ponds_trust(puddle_ponds *p, const char *id, const unsigned char seal_key[32], const char *info, size_t len);

/* Forget a Pond, and everything kept of it. 0, or -1 if there was none. */
int puddle_ponds_remove(puddle_ponds *p, const char *id);

/* What another of the owner's devices needs to be in this Pond too, a JSON object (malloc'd; free() it): where it is, its
 * keys, and the key this Puddle keeps to unlock it. The same for the same contents. 0, 1 no such Pond, -1. */
int puddle_ponds_export(puddle_ponds *p, const char *id, char **json);
/* For one held already: take over the unlock key, if we have none. */
void puddle_ponds_adopt_unlock(puddle_ponds *p, const char *id, const char *unlock, const char *unlock_kid);

/* A number that changes whenever anything kept here does: the app polls it to know when to look again. */
uint64_t puddle_ponds_version(puddle_ponds *p);

/* ---- files (docs/ponds.md, "Files") ---- */

/* The largest file the Pond takes, as its /info says: 0 if it has turned files off, -1 if it says nothing (it takes none). */
int64_t puddle_ponds_files_max(puddle_ponds *p, const char *id);

/* Every file the kept messages carry, newest message first: `fn` per file until it returns nonzero. 0, or -1 no such Pond.
 * A picture's thumbnail is a file of its own, given before it, as PUDDLE_POND_THUMB; the picture is then PUDDLE_POND_STOOD_IN. */
enum { PUDDLE_POND_PLAIN, PUDDLE_POND_THUMB, PUDDLE_POND_STOOD_IN };
typedef int (*puddle_pond_file_fn)(void *user, int64_t channel, int64_t message, const char *file, int64_t size, int kind);
int puddle_ponds_files(puddle_ponds *p, const char *id, puddle_pond_file_fn fn, void *user);

/* Does kept message `message` of `channel` carry `file`? 0 with its size, 1 not kept or not carried, -1 no such channel. */
int puddle_ponds_message_file(puddle_ponds *p, const char *id, int64_t channel, int64_t message, const char *file, int64_t *size);

/* ---- pictures (docs/ponds.md, "Pictures") ---- */

/* Every picture the Pond shows us: its icon, then those in its members' profiles, each once: `fn` per picture until it returns
 * nonzero. 0, or -1 no such Pond. */
typedef int (*puddle_pond_picture_fn)(void *user, const char *hash, const char *mime, int64_t size);
int puddle_ponds_pictures(puddle_ponds *p, const char *id, puddle_pond_picture_fn fn, void *user);

/* Something the owner sees of the Pond changed outside what is kept here (a file arrived): the version moves on. */
void puddle_ponds_touch(puddle_ponds *p, const char *id);

/* How a message's files are written for the owner: one file (`json`, as kept) to `w`. The owner's routes say what is here of
 * each (objects/file.hpp); NULL writes them as kept. */
typedef struct {
    void (*write)(void *user, puddle_jw *w, int64_t channel, int64_t message, const char *json, size_t len);
    void *user;
} puddle_pond_file_writer;

/* ---- roles (the Pond's docs/design.md, "Roles") ---- */

/* The open offer of a role the Pond made us (its id), or 0. */
int64_t puddle_ponds_offer(puddle_ponds *p, const char *id);
/* The owner answered it: the offer is gone, and our role is `role` (NULL: unchanged). */
void puddle_ponds_answered(puddle_ponds *p, const char *id, const char *role);

/* ---- direct messages (docs/pond-dms.md) ---- */

/* Does the Pond relay direct messages between members (its "dms", protocol 8)? 1 yes, 0 its admin turned them off, -1 it says
 * nothing of them (or no such Pond). `files_max` (may be NULL): the largest file one may carry, 0 none. */
int puddle_ponds_dms(puddle_ponds *p, const char *id, int64_t *files_max);
/* A member of the Pond, as it last said: their profile there (malloc'd, cleaned JSON, "" for none; `profile` may be NULL) and
 * whether they take direct messages. 0, 1 not a member (now), -1 no such Pond. */
int puddle_ponds_member(puddle_ponds *p, const char *id, const char *member, char **profile, size_t *len, int *dms);
/* The Pond's name, and our own id in it (the owner's). 0, or -1 no such Pond. */
int puddle_ponds_name(puddle_ponds *p, const char *id, char *out, size_t cap);
int puddle_ponds_me(puddle_ponds *p, const char *id, char out[PUDDLE_USER_ID_LEN + 1]);

/* ---- for the owner's routes (openapi.yaml, "ponds") ---- */

/* [{id, name, description, icon, address, status, channels: [...]}]: `icon` {hash, mime, size} or null; each channel with its `kind`, and a voice channel with who is
 * in it now (`voice`: [{member, slot, muted, deafened, camera, screen}]) */
void puddle_ponds_write_list(puddle_ponds *p, puddle_jw *w);
/* {id, name, ..., channels, members, me}. 0, or 1 if there is no such Pond. */
int puddle_ponds_write_one(puddle_ponds *p, const char *id, puddle_jw *w);
/* Is `channel` one of the Pond's channels? */
int puddle_ponds_has_channel(puddle_ponds *p, const char *id, int64_t channel);

/* ---- voice channels (the Pond's docs/voice.md; docs/ponds.md, "Voice channels") ---- */

/* 1 a voice channel, 0 a text one, -1 no such channel. */
int puddle_ponds_channel_kind(puddle_ponds *p, const char *id, int64_t channel);
/* Does the Pond's /info list `feature` ("voice", "files", ...)? */
int puddle_ponds_has_feature(puddle_ponds *p, const char *id, const char *feature);
/* Who has `slot` in voice channel `channel` now, as the Pond last said: 0 with their id, -1 if nobody we know of. */
int puddle_ponds_voice_member(puddle_ponds *p, const char *id, int64_t channel, int slot, char out[PUDDLE_USER_ID_LEN + 1]);
/* How often a moderator has disconnected us from the Pond's voice since this Puddle started (protocol 13): a voice session that
 * sees this go up has ended. */
int64_t puddle_ponds_voice_kicks(puddle_ponds *p, const char *id);
/* Who is in voice channel `channel` now, as the Pond last said: a malloc'd list (free() it). 0, or -1 no such Pond. */
typedef struct {
    char member[PUDDLE_USER_ID_LEN + 1];
    int slot, muted, deafened, camera, screen;
} puddle_pond_in_voice;
int puddle_ponds_voice_list(puddle_ponds *p, const char *id, int64_t channel, puddle_pond_in_voice **out, size_t *n);
/* Is `member` (NULL: us) in voice channel `channel`, as the Pond last said? */
int puddle_ponds_in_voice(puddle_ponds *p, const char *id, int64_t channel, const char *member);
/* Up to `limit` messages of `channel` before `before` (0 = the newest), oldest first, as {"items": [...], "more": bool}, if what
 * is kept can answer: 0. 1 if the Pond must be asked (older than what is kept); -1 no such Pond or channel. */
int puddle_ponds_write_messages(puddle_ponds *p, const char *id, int64_t channel, int64_t before, int limit, puddle_jw *w,
                                const puddle_pond_file_writer *files);
/* Write a page of history as the Pond gave it (newest first) in the same shape, oldest first. 0 or -1 if malformed. */
int puddle_ponds_write_page(const char *json, size_t len, int asked, puddle_jw *w, const puddle_pond_file_writer *files);
/* One message as the Pond gave it (an edit's answer), as the owner's routes write messages. 0 or -1 if malformed. */
int puddle_ponds_write_message(const char *json, size_t len, puddle_jw *w, const puddle_pond_file_writer *files);
/* The message log as the Pond gave it (protocol 14; the Pond's docs/design.md, "Editing and deleting messages"), cleaned:
 * {"items": [...]}, newest first; or, with `one`, a single message's versions. Each message as a message, with `deleted`
 * ({ts, by}), `versions` ([{text, ts, until, files: [ids]}], oldest first) and `removed` (the ids of its files an edit
 * dropped); its files written by `files`, as a message's. 0 or -1 if malformed. */
int puddle_ponds_write_log(const char *json, size_t len, int one, puddle_jw *w, const puddle_pond_file_writer *files);

/* Pond folders still named by the Ponds' ids (from before format version 3, or written without the history key): how many,
 * and each moved to its tag's name (puddle_pond_folder) with `step(ctx)` after each (nonzero stops: 1). 0, 1 stopped, -1. Run
 * before the Ponds are opened. (storage/migrate.h, version 3, "names") */
int puddle_ponds_legacy_count(puddle_storage *st);
int puddle_ponds_move_legacy(puddle_storage *st, int (*step)(void *ctx), void *ctx);

#ifdef __cplusplus
}

#include <string>

/* A Pond's folder in the data folder: ponds/<its id>, or once there is the history key ponds/<the tag of its id> (kind "pond"),
 * so which Ponds this Puddle follows isn't shown by the names. */
std::string puddle_pond_folder(puddle_storage *st, const char *pond_id);
#endif
#endif
