#ifndef PUDDLE_KEYRING_H
#define PUDDLE_KEYRING_H

/* The keyring: the history key, wrapped once for each way this Puddle can be unlocked (the Puddle Protocol's Storage at rest,
 * the wiki's protocol/storage, "The keyring"). Kept as keyring.json at the top of the data folder, in the clear: it is what is
 * read before anything can be unlocked, and everything in it is wrapped or sealed.
 *
 * Ways in (`kind`):
 *   identity    sealed to the identity's encryption key: always there, so the recovery phrase always gets it back
 *   keychain    a key the operating system keeps for this user (platform/keychain.h): nothing to type
 *   passphrase  scrypt of a passphrase
 *   secret      a secret given to a container, from a file
 *
 * Opening one gives the history key, which storage then uses (puddle_storage_set_history_key). Changing the ways in rewrites
 * only keyring.json, and needs the history key (an unlocked Puddle). A kind this version doesn't know is kept as it is. */

#include "storage/storage.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_KEYRING_FILE "keyring.json"
#define PUDDLE_PASSPHRASE_MIN 8 /* characters (bytes of UTF-8): shorter ones are refused */
#define PUDDLE_SECRET_MIN 16    /* bytes of a container secret */

/* 1 if this data folder has a keyring, else 0. */
int puddle_keyring_exists(puddle_storage *st);

/* Make a history key, and a keyring holding it sealed to `enc_pub` (the identity's encryption key). Refuses if there is one
 * already. 0 and the key in `hk`, or -1 with why. */
int puddle_keyring_create(puddle_storage *st, const unsigned char enc_pub[32], unsigned char hk[32], char *err, size_t errlen);
/* The same around a history key there is already (one a backup brought). */
int puddle_keyring_create_with(puddle_storage *st, const unsigned char enc_pub[32], const unsigned char hk[32], char *err,
                               size_t errlen);

/* Is there a way in of this kind? 1 or 0. */
int puddle_keyring_has(puddle_storage *st, const char *kind);

/* Unlocking: each gives the history key in `hk`. 0; 1 if there is no way in of that kind (or, for the keychain, nothing kept
 * under it); -1 with why (a wrong passphrase, a damaged keyring). */
int puddle_keyring_open_identity(puddle_storage *st, const unsigned char enc_sk[32], unsigned char hk[32], char *err, size_t errlen);
int puddle_keyring_open_keychain(puddle_storage *st, unsigned char hk[32], char *err, size_t errlen);
int puddle_keyring_open_passphrase(puddle_storage *st, const char *passphrase, unsigned char hk[32], char *err, size_t errlen);
int puddle_keyring_open_secret(puddle_storage *st, const void *secret, size_t len, unsigned char hk[32], char *err, size_t errlen);

/* Adding or replacing a way in, with the history key in hand. A passphrase: at least PUDDLE_PASSPHRASE_MIN; `log2_n` 0 for the
 * default cost (17). The keychain: a new key kept by the operating system. 0, or -1 with why. */
int puddle_keyring_set_passphrase(puddle_storage *st, const unsigned char hk[32], const char *passphrase, unsigned log2_n, char *err,
                                  size_t errlen);
int puddle_keyring_set_secret(puddle_storage *st, const unsigned char hk[32], const void *secret, size_t len, char *err, size_t errlen);
int puddle_keyring_set_keychain(puddle_storage *st, const unsigned char hk[32], char *err, size_t errlen);
/* Seal it again to the identity's new encryption key (after its keys are rolled). */
int puddle_keyring_reseal(puddle_storage *st, const unsigned char hk[32], const unsigned char enc_pub[32], char *err, size_t errlen);

/* Take a way in away (for the keychain, the system forgets its key too). The identity's can't be: it is how the recovery
 * phrase gets history back. 0, 1 if there was none, -1 with why. */
int puddle_keyring_remove(puddle_storage *st, const char *kind, char *err, size_t errlen);

/* The kinds there are, comma-separated ("identity,keychain"), for showing. */
int puddle_keyring_kinds(puddle_storage *st, char *out, size_t cap);

/* Unlock without asking anyone: a container secret if `secret_file` names one (its contents, trailing newlines left out), then
 * the keychain. 0 and the key in `hk`; 1 if neither could (ask for the passphrase, or wait); -1 with why if one was there and
 * failed (a secret file that can't be read or doesn't fit). */
int puddle_keyring_unlock_quietly(puddle_storage *st, const char *secret_file, unsigned char hk[32], char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
