/* The keyring (core/keyring.h) and what storage encrypts with the history key (storage/storage.h). The system's keychain is
 * tried only with PUDDLE_TEST_KEYCHAIN=1, so a test run never writes into the keyring of whoever runs it. */
#include "core/keyring.h"

#include "base/history.h"
#include "platform/fsutil.h"
#include "platform/keychain.h"

#include <errno.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static const char *driver = "";
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #cond, driver); failures++; } } while (0)

static int rm_cb(const char *p, const struct stat *sb, int t, struct FTW *f) { (void)sb; (void)t; (void)f; remove(p); return 0; }

static void identity_pair(unsigned char sk[32], unsigned char pk[32])
{
    for (int i = 0; i < 32; i++) sk[i] = (unsigned char)(i * 3 + 1);
    pp_x25519_public(sk, pk);
}

/* what is encrypted, and what isn't, on any driver */
static void encrypts(puddle_storage *s)
{
    unsigned char hk[32], other[32];
    char *data;
    size_t len;
    CHECK(puddle_history_key_new(hk) == 0 && puddle_history_key_new(other) == 0);

    /* before the key: kept as it is (an install not encrypted yet) */
    CHECK(puddle_blob_put(s, "identity/keys", "plain keys", 10) == 0);
    CHECK(puddle_blob_get(s, "identity/keys", 0, &data, &len) == 0 && len == 10 && !memcmp(data, "plain keys", 10));
    free(data);
    CHECK(puddle_storage_seal_pending(s) == -1); /* nothing to do it with */

    puddle_storage_set_history_key(s, hk);
    CHECK(puddle_storage_keyed(s));
    CHECK(puddle_storage_seal_pending(s) == 1); /* the keys, now encrypted */
    CHECK(puddle_storage_seal_pending(s) == 0);
    CHECK(puddle_blob_get(s, "identity/keys", 0, &data, &len) == 0 && len == 10 && !memcmp(data, "plain keys", 10));
    free(data);
    CHECK(puddle_secret_put(s, "owner-token", "token\n", 6) == 0);
    CHECK(puddle_secret_get(s, "owner-token", &data, &len) == 0 && len == 6 && !memcmp(data, "token\n", 6));
    free(data);
    CHECK(puddle_record_put(s, "state", "blocks.tsv", "x\t1\n", 4) == 0); /* not one that is encrypted yet */

    /* a reader and a writer see the plaintext; a new identity being put in place is encrypted too */
    puddle_reader *r = puddle_blob_open(s, "identity/keys");
    char buf[16];
    CHECK(r && puddle_reader_size(r) == 10 && puddle_reader_read(r, 6, buf, sizeof buf) == 4 && !memcmp(buf, "keys", 4));
    if (r) puddle_reader_close(r);
    puddle_blob_writer *w = puddle_blob_create(s, "identity.new-7/keys");
    CHECK(w && puddle_blob_write(w, "new ", 4) == 0 && puddle_blob_write(w, "keys", 4) == 0 && puddle_blob_commit(w) == 0);
    CHECK(puddle_blob_move(s, "identity.new-7", "identity.moved") == 0);
    CHECK(puddle_blob_get(s, "identity.moved/keys", 0, &data, &len) == 0 && len == 8 && !memcmp(data, "new keys", 8));
    free(data);
    /* appended to: one frame each, read back whole */
    CHECK(puddle_blob_append(s, "identity.log/keys", "a\n", 2) == 0 && puddle_blob_append(s, "identity.log/keys", "b\n", 2) == 0);
    CHECK(puddle_blob_get(s, "identity.log/keys", 0, &data, &len) == 0 && len == 4 && !memcmp(data, "a\nb\n", 4));
    free(data);
    /* bigger than a frame */
    size_t big = 200000;
    char *lots = malloc(big);
    for (size_t i = 0; lots && i < big; i++) lots[i] = (char)(i * 13);
    CHECK(lots && puddle_blob_put(s, "identity/keys", lots, big) == 0);
    CHECK(puddle_blob_get(s, "identity/keys", 0, &data, &len) == 0 && len == big && !memcmp(data, lots, big));
    free(data);
    CHECK(puddle_blob_get(s, "identity/keys", big - 1, &data, &len) == -1 && errno == EFBIG);
    free(lots);

    /* with another key, or none: not readable */
    puddle_storage_set_history_key(s, other);
    CHECK(puddle_blob_get(s, "identity/keys", 0, &data, &len) == -1 && errno == EBADMSG);
    puddle_storage_set_history_key(s, NULL);
    CHECK(!puddle_storage_keyed(s));
    CHECK(puddle_secret_get(s, "owner-token", &data, &len) == -1 && errno == EACCES);
    CHECK(puddle_blob_open(s, "identity/keys") == NULL);
    CHECK(puddle_record_get(s, "state", "blocks.tsv", &data, &len) == 0); /* the rest as it was */
    free(data);
    puddle_storage_set_history_key(s, hk);
}

static void keyring(puddle_storage *s, const char *dir)
{
    unsigned char sk[32], pk[32], hk[32], got[32];
    char err[300], kinds[200];
    identity_pair(sk, pk);
    CHECK(!puddle_keyring_exists(s));
    CHECK(puddle_keyring_open_passphrase(s, "whatever", got, err, sizeof err) == 1); /* no keyring: nothing to open */
    CHECK(puddle_keyring_create(s, pk, hk, err, sizeof err) == 0 && puddle_keyring_exists(s));
    CHECK(puddle_keyring_create(s, pk, got, err, sizeof err) == -1);                  /* never over one */
    CHECK(puddle_keyring_kinds(s, kinds, sizeof kinds) == 0 && !strcmp(kinds, "identity"));

    /* the identity: the recovery phrase's way back */
    CHECK(puddle_keyring_open_identity(s, sk, got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    unsigned char wrong[32];
    memcpy(wrong, sk, 32);
    wrong[5] ^= 1; /* not byte 0's low bits, which X25519 clears anyway */
    CHECK(puddle_keyring_open_identity(s, wrong, got, err, sizeof err) == -1);

    /* a passphrase (a small cost here; the real one is 17) */
    CHECK(puddle_keyring_open_passphrase(s, "a good passphrase", got, err, sizeof err) == 1);
    CHECK(puddle_keyring_set_passphrase(s, hk, "short", 10, err, sizeof err) == -1 && strstr(err, "at least"));
    CHECK(puddle_keyring_set_passphrase(s, hk, "a good passphrase", 10, err, sizeof err) == 0);
    CHECK(puddle_keyring_open_passphrase(s, "a good passphrase", got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    CHECK(puddle_keyring_open_passphrase(s, "a bad passphrase", got, err, sizeof err) == -1 && strstr(err, "isn't the passphrase"));
    CHECK(puddle_keyring_set_passphrase(s, hk, "another passphrase", 10, err, sizeof err) == 0); /* replaced, not added */
    CHECK(puddle_keyring_open_passphrase(s, "a good passphrase", got, err, sizeof err) == -1);
    CHECK(puddle_keyring_open_passphrase(s, "another passphrase", got, err, sizeof err) == 0);
    unsigned char not_it[32];
    CHECK(puddle_history_key_new(not_it) == 0 && puddle_keyring_set_passphrase(s, not_it, "a third passphrase", 10, err, sizeof err) == -1);

    /* a container secret, from a file */
    const char *secret = "0123456789abcdef-container";
    CHECK(puddle_keyring_set_secret(s, hk, "too short", 9, err, sizeof err) == -1);
    CHECK(puddle_keyring_set_secret(s, hk, secret, strlen(secret), err, sizeof err) == 0);
    CHECK(puddle_keyring_open_secret(s, secret, strlen(secret), got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    char file[700];
    snprintf(file, sizeof file, "%s/secret.txt", dir);
    FILE *f = fopen(file, "w");
    if (f) { fprintf(f, "%s\n", secret); fclose(f); }
    memset(got, 0, 32);
    CHECK(puddle_keyring_unlock_quietly(s, file, got, err, sizeof err) == 0 && !memcmp(got, hk, 32)); /* the newline left out */
    CHECK(puddle_keyring_unlock_quietly(s, NULL, got, err, sizeof err) == 1);                          /* nothing quiet: ask */
    snprintf(file, sizeof file, "%s/no-such-file", dir);
    CHECK(puddle_keyring_unlock_quietly(s, file, got, err, sizeof err) == -1);

    CHECK(puddle_keyring_kinds(s, kinds, sizeof kinds) == 0 && !strcmp(kinds, "identity,passphrase,secret"));
    CHECK(puddle_keyring_remove(s, "identity", err, sizeof err) == -1);
    CHECK(puddle_keyring_remove(s, "secret", err, sizeof err) == 0 && puddle_keyring_remove(s, "secret", err, sizeof err) == 1);
    CHECK(puddle_keyring_open_secret(s, secret, strlen(secret), got, err, sizeof err) == 1);

    /* rolled keys: sealed again to the new one */
    unsigned char sk2[32], pk2[32];
    for (int i = 0; i < 32; i++) sk2[i] = (unsigned char)(200 - i);
    pp_x25519_public(sk2, pk2);
    CHECK(puddle_keyring_reseal(s, hk, pk2, err, sizeof err) == 0);
    CHECK(puddle_keyring_open_identity(s, sk2, got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    CHECK(puddle_keyring_open_identity(s, sk, got, err, sizeof err) == -1);

    /* a kind this version doesn't know is kept as it is */
    char *text;
    size_t len;
    CHECK(puddle_blob_get(s, PUDDLE_KEYRING_FILE, 0, &text, &len) == 0);
    if (text) {
        char *end = strrchr(text, ']');
        char grown[8192];
        if (end && len < 7000) {
            snprintf(grown, sizeof grown, "%.*s,{\"kind\":\"future\",\"x\":1}%s", (int)(end - text), text, end);
            CHECK(puddle_blob_put(s, PUDDLE_KEYRING_FILE, grown, strlen(grown)) == 0);
        }
        free(text);
    }
    CHECK(puddle_keyring_set_passphrase(s, hk, "a fourth passphrase", 10, err, sizeof err) == 0);
    CHECK(puddle_blob_get(s, PUDDLE_KEYRING_FILE, 0, &text, &len) == 0 && strstr(text, "{\"kind\":\"future\",\"x\":1}"));
    free(text);

    /* the keyring is never itself encrypted: it is what is read first */
    CHECK(puddle_blob_get(s, PUDDLE_KEYRING_FILE, 0, &text, &len) == 0 && text[0] == '{');
    free(text);
    CHECK(puddle_blob_put(s, PUDDLE_KEYRING_FILE, "{nonsense", 9) == 0);
    CHECK(puddle_keyring_open_identity(s, sk2, got, err, sizeof err) == -1 && strstr(err, "damaged"));
}

static void keychain(puddle_storage *s)
{
    const char *on = getenv("PUDDLE_TEST_KEYCHAIN");
    if (!on || strcmp(on, "1") != 0 || !puddle_keychain_available()) {
        printf("keyring_test: the system's keychain not tried (PUDDLE_TEST_KEYCHAIN=1 to try it)\n");
        return;
    }
    unsigned char sk[32], pk[32], hk[32], got[32];
    char err[300];
    identity_pair(sk, pk);
    puddle_blob_remove(s, PUDDLE_KEYRING_FILE);
    CHECK(puddle_keyring_create(s, pk, hk, err, sizeof err) == 0);
    CHECK(puddle_keyring_set_keychain(s, hk, err, sizeof err) == 0);
    CHECK(puddle_keyring_open_keychain(s, got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    memset(got, 0, 32);
    CHECK(puddle_keyring_unlock_quietly(s, NULL, got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    CHECK(puddle_keyring_set_keychain(s, hk, err, sizeof err) == 0); /* replaced: the old key is forgotten */
    CHECK(puddle_keyring_open_keychain(s, got, err, sizeof err) == 0 && !memcmp(got, hk, 32));
    CHECK(puddle_keyring_remove(s, "keychain", err, sizeof err) == 0);
    CHECK(puddle_keyring_open_keychain(s, got, err, sizeof err) == 1);
    printf("keyring_test: the system's keychain tried\n");
}

int main(void)
{
    const char *base = getenv("TMPDIR");
    char root[512], err[300];
    snprintf(root, sizeof root, "%s/puddle-keyring-XXXXXX", base ? base : "/tmp");
    if (!mkdtemp(root)) return 2;
    if (!getenv("PUDDLE_TEST_KEYCHAIN"))
        setenv("PUDDLE_NO_KEYCHAIN", "1", 1);

    driver = "memory";
    puddle_storage *m = puddle_storage_open_memory();
    encrypts(m);
    keyring(m, root);
    puddle_storage_close(m);

    driver = "files";
    puddle_storage *f = puddle_storage_open_files(root, err, sizeof err);
    encrypts(f);
    /* on disk: encrypted, not the plaintext */
    char path[700], raw[64];
    snprintf(path, sizeof path, "%s/state/owner-token", root);
    FILE *fp = fopen(path, "rb");
    size_t n = fp ? fread(raw, 1, sizeof raw, fp) : 0;
    if (fp) fclose(fp);
    CHECK(n > 4 && !memcmp(raw, "PDLB", 4) && !memmem(raw, n, "token", 5));
    keyring(f, root);
    keychain(f);
    puddle_storage_close(f);

    nftw(root, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
    if (failures) fprintf(stderr, "keyring_test: %d failure(s)\n", failures);
    else printf("keyring_test: all good\n");
    return failures ? 1 : 0;
}
