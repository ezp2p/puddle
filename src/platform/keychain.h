#ifndef PUDDLE_KEYCHAIN_H
#define PUDDLE_KEYCHAIN_H

/* The operating system's own place for secrets, which unlocks with the user's login: the macOS Keychain, Windows' DPAPI, the
 * Linux Secret Service (GNOME Keyring, KWallet). It keeps one 32-byte key per entry, the key a keyring entry of kind
 * "keychain" is wrapped under (core/keyring.h).
 *
 * PUDDLE_NO_KEYCHAIN=1 in the environment says there is none (tests, and anyone who would rather type a passphrase). */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 if there is one that can be used now (a Linux desktop session with a Secret Service running, say), else 0. */
int puddle_keychain_available(void);

/* Keep `key` under `name`. `stored` gets what must be kept beside it in the keyring entry, "" on most systems; on Windows the
 * key protected by DPAPI (hex), since DPAPI keeps nothing itself. 0, or -1. */
int puddle_keychain_put(const char *name, const unsigned char key[32], char *stored, size_t cap);

/* The key kept under `name` (with what put gave in `stored`). 0, 1 if there is none, -1 if it can't be asked now. */
int puddle_keychain_get(const char *name, const char *stored, unsigned char key[32]);

/* Forget it: 0, also if there was none. */
int puddle_keychain_remove(const char *name, const char *stored);

#ifdef __cplusplus
}
#endif
#endif
