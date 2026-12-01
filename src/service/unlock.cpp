/* service/unlock.h */
#include "service/unlock.h"

#include "core/identity.h"
#include "core/keyring.h"
#include "core/phrase.h"
#include "platform/fsutil.h"
#include "platform/keychain.h"

#include <openssl/crypto.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

static void seterr(char *err, size_t n, const char *msg)
{
    if (err && n)
        snprintf(err, n, "%s", msg);
}

/* unlocked: remembered for the process, for this data folder */
static void unlocked(const puddle_config *cfg, const unsigned char hk[32])
{
    puddle_storage_remember_history_key(cfg->data_dir, hk);
}

puddle_unlock_result puddle_unlock_start(const puddle_config *cfg, unsigned char hk[32], char *err, size_t errlen)
{
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, errlen);
    if (!st)
        return PUDDLE_UNLOCK_FAILED;
    puddle_unlock_result r;
    char kinds[256] = "";
    if (!puddle_keyring_exists(st)) {
        r = PUDDLE_UNLOCK_NO_KEYRING;
    } else if (puddle_storage_history_key(st, hk) == 0 && puddle_keyring_kinds(st, kinds, sizeof kinds) == 0 &&
               !strcmp(kinds, "identity")) {
        r = PUDDLE_UNLOCK_NO_KEYRING; /* just restored, unlocked by the recovery phrase: no way in of its own yet */
    } else {
        int rc = puddle_keyring_unlock_quietly(st, puddle_config_secret_file(cfg), hk, err, errlen);
        r = rc == 0 ? PUDDLE_UNLOCKED : rc == 1 ? PUDDLE_UNLOCK_ASK : PUDDLE_UNLOCK_FAILED;
    }
    puddle_storage_close(st);
    if (r == PUDDLE_UNLOCKED)
        unlocked(cfg, hk);
    return r;
}

int puddle_unlock_passphrase(const puddle_config *cfg, const char *passphrase, unsigned char hk[32], char *err, size_t errlen)
{
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, errlen);
    if (!st)
        return -1;
    int rc = puddle_keyring_open_passphrase(st, passphrase, hk, err, errlen);
    puddle_storage_close(st);
    if (rc == 1)
        seterr(err, errlen, "this Puddle has no passphrase to unlock with");
    if (rc != 0)
        return -1;
    unlocked(cfg, hk);
    return 0;
}

int puddle_unlock_typed(const puddle_config *cfg, const char *typed, unsigned char hk[32], int *was_phrase, char *err, size_t errlen)
{
    if (was_phrase)
        *was_phrase = 0;
    if (puddle_phrase_parse(typed, NULL) != PUDDLE_PHRASE_OK)
        return puddle_unlock_passphrase(cfg, typed, hk, err, errlen);
    unsigned char sk[32], pk[32];
    if (puddle_identity_phrase_enc(typed, sk, pk, err, errlen) != 0)
        return -1;
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, errlen);
    int rc = st ? puddle_keyring_open_identity(st, sk, hk, err, errlen) : -1;
    OPENSSL_cleanse(sk, sizeof sk);
    puddle_storage_close(st);
    if (rc == 1)
        seterr(err, errlen, "this Puddle has no keyring");
    if (rc != 0)
        return -1;
    if (was_phrase)
        *was_phrase = 1;
    unlocked(cfg, hk);
    return 0;
}

/* a small file's contents, trailing newlines left out */
static int read_file(const char *path, char *out, size_t cap, size_t *len)
{
    int fd = puddle_fd_open(path, PUDDLE_F_READ);
    if (fd < 0)
        return -1;
    int64_t n = puddle_fd_read(fd, out, cap);
    puddle_fd_close(fd);
    if (n < 0 || (size_t)n == cap)
        return -1;
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r'))
        n--;
    *len = (size_t)n;
    return 0;
}

int puddle_unlock_setup(const puddle_config *cfg, const char *passphrase, int keychain, unsigned char hk[32], char *err, size_t errlen)
{
    const char *secret_file = puddle_config_secret_file(cfg);
    int want_keychain = keychain && puddle_keychain_available();
    if (!passphrase && !want_keychain && !*secret_file) {
        seterr(err, errlen, "there is nothing to unlock it with: give a passphrase, a container secret (unlock_secret_file), or use "
                            "the system's keychain");
        return -1;
    }
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, errlen);
    if (!st)
        return -1;
    int rc = -1, had = puddle_keyring_exists(st);
    if (had) { /* one a restore made, already unlocked (puddle_backup_restore): only the ways in are added */
        if (puddle_storage_history_key(st, hk) != 0) {
            seterr(err, errlen, "this Puddle has a keyring already: unlock it first");
            goto out;
        }
    } else {
        unsigned char enc_pub[32];
        puddle_identity *id = puddle_identity_open_with(st, err, errlen); /* its keys are not encrypted yet: no keyring */
        if (!id)
            goto out;
        puddle_identity_public(id, NULL, enc_pub, NULL);
        puddle_identity_close(id);
        if (puddle_keyring_create(st, enc_pub, hk, err, errlen) != 0)
            goto out;
    }
    if (*secret_file) {
        char secret[4096];
        size_t len = 0;
        if (read_file(secret_file, secret, sizeof secret, &len) != 0) {
            snprintf(err, errlen, "cannot read the container secret in %s", secret_file);
            goto undo;
        }
        int bad = puddle_keyring_set_secret(st, hk, secret, len, err, errlen);
        OPENSSL_cleanse(secret, sizeof secret);
        if (bad)
            goto undo;
    }
    if (want_keychain && puddle_keyring_set_keychain(st, hk, err, errlen) != 0)
        goto undo;
    if (passphrase && puddle_keyring_set_passphrase(st, hk, passphrase, 0, err, errlen) != 0)
        goto undo;
    puddle_storage_set_history_key(st, hk);
    if (puddle_storage_seal_pending(st) < 0) {
        seterr(err, errlen, "cannot encrypt the identity's keys");
        goto out; /* the keyring stays: the next start tries again */
    }
    unlocked(cfg, hk);
    rc = 0;
    goto out;
undo: /* nothing was encrypted yet (or, for a keyring there was, nothing else changed): as it was */
    if (puddle_keychain_available() && want_keychain)
        puddle_keyring_remove(st, "keychain", NULL, 0);
    if (!had)
        puddle_blob_remove(st, PUDDLE_KEYRING_FILE);
    OPENSSL_cleanse(hk, 32);
out:
    puddle_storage_close(st);
    return rc;
}
