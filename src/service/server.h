#ifndef PUDDLE_SERVER_H
#define PUDDLE_SERVER_H

#include "core/config.h"
#include "core/identity.h"
#include "core/profile.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct puddle_server puddle_server;

/* Open the data directory (locked: a second Puddle on the same directory fails), load/generate
 * TLS material and bind the listening socket. NULL + message in `err` on failure. */
puddle_server *puddle_server_create(const puddle_config *cfg, char *err, size_t errlen);
/* The same, with the history key (core/keyring.h) that unlocks the data folder: what is kept encrypted is read and written
 * through it, and what should be encrypted and isn't yet is, at start. NULL `hk` is puddle_server_create: nothing is
 * encrypted (tests, and an install that has no way in yet). */
puddle_server *puddle_server_create_unlocked(const puddle_config *cfg, const unsigned char *hk, char *err, size_t errlen);

/* Told how far encrypting a data folder from before has got (storage/migrate.h: `stage` "backup", "chats" or "encrypt"), on the
 * thread that creates the Puddle, while it does. One listener for the process; NULL stops it. */
typedef void (*puddle_server_progress_fn)(void *user, const char *stage, uint64_t done, uint64_t total);
void puddle_server_on_progress(puddle_server_progress_fn fn, void *user);
/* Where the backup made before encrypting a data folder from before is, if this start made one or carried on from one: "" if
 * not. */
const char *puddle_server_migration_backup(puddle_server *s);

struct puddle_store;
/* Opened by puddle_server_create; valid until puddle_server_destroy. */
struct puddle_store *puddle_server_store(puddle_server *s);
struct puddle_profiles *puddle_server_profiles(puddle_server *s);
puddle_identity *puddle_server_identity(puddle_server *s);
/* What it is made of (core/context.h), for tests that call a part of it directly. */
struct puddle_ctx *puddle_server_context(puddle_server *s);
/* The owner token (core/auth.h): for the app that runs this Puddle, which talks to it over the owner API. Secret. */
const char *puddle_server_owner_token(puddle_server *s);
puddle_assignments *puddle_server_assignments(puddle_server *s);
struct puddle_streams *puddle_server_streams(puddle_server *s);
struct puddle_people *puddle_server_people(puddle_server *s);
struct puddle_outbox *puddle_server_outbox(puddle_server *s);
/* Its calls (federation/calls.h), once it runs: NULL before, after, or without calls. The window hands its audio to them. */
struct puddle_calls *puddle_server_calls(puddle_server *s);
struct puddle_groups *puddle_server_groups(puddle_server *s);

/* The owner picked a file on this computer, open as `fd`: take it into the Puddle (cloned where the file system can, else
 * copied; storage/files.h) and say its id, ready to send in a message. Only for the app the Puddle runs inside: there is
 * no route for it, so nothing on the network can make the Puddle read a file outside its data folder. Blocks while the
 * file is copied and hashed; call it off the window's thread. 0; -2 if it is empty or over files.max_size; -1. */
int puddle_server_take_file(puddle_server *s, int fd, char id[65]);

/* Accept loop; blocks until puddle_server_stop(), then drains in-flight
 * connections. Returns 0 on clean stop. */
int puddle_server_run(puddle_server *s);

/* Ask run() to return. Thread-safe and async-signal-safe. */
void puddle_server_stop(puddle_server *s);

/* Only after run() has returned (or was never called). */
void puddle_server_destroy(puddle_server *s);

#ifdef __cplusplus
}
#endif
#endif
