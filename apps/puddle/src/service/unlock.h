#ifndef PUDDLE_UNLOCK_H
#define PUDDLE_UNLOCK_H

/* Unlocking the data folder at start (core/keyring.h), the same for puddled and the app. Whatever unlocks it is remembered for
 * the process (puddle_storage_remember_history_key), so everything that opens the data folder afterwards reads it unlocked.
 *
 *   puddle_unlock_start       without asking anyone: a container secret (the config's unlock_secret_file), then the system's
 *                             keychain
 *   puddle_unlock_passphrase  what the owner typed
 *   puddle_unlock_setup       a keyring for the identity here, the first time (a new identity, or one from before
 *                             encryption), with the ways in chosen; and what should be encrypted, encrypted. After a
 *                             restore, which brings the keyring and leaves it unlocked, only the ways in. */

#include "core/config.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PUDDLE_UNLOCKED = 0,
    PUDDLE_UNLOCK_ASK = 1,         /* a keyring, but nothing quiet opens it: ask for the passphrase, or wait locked */
    PUDDLE_UNLOCK_NO_KEYRING = 2,  /* none yet, or (just restored) only the recovery phrase's: set one up (puddle_unlock_setup) */
    PUDDLE_UNLOCK_FAILED = -1      /* with why */
} puddle_unlock_result;

puddle_unlock_result puddle_unlock_start(const puddle_config *cfg, unsigned char hk[32], char *err, size_t errlen);

/* What the owner typed: the passphrase, or the recovery phrase (always a way in: a lost keychain, a forgotten passphrase),
 * told apart by its shape. 0 (`*was_phrase` 1 if it was the recovery phrase, when not NULL), or -1 with why. */
int puddle_unlock_passphrase(const puddle_config *cfg, const char *passphrase, unsigned char hk[32], char *err, size_t errlen);
int puddle_unlock_typed(const puddle_config *cfg, const char *typed, unsigned char hk[32], int *was_phrase, char *err, size_t errlen);

/* Set up the keyring: always the identity's way in; then the config's container secret if it names one, the system's keychain
 * if `keychain` (and there is one), and `passphrase` if not NULL. At least one of those three must be given. 0, or -1 with
 * why. */
int puddle_unlock_setup(const puddle_config *cfg, const char *passphrase, int keychain, unsigned char hk[32], char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
