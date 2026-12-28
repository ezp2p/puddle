#include "core/devsync.h"

#include "core/account.h"

#include "base/hash.h"

#include <openssl/rand.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int puddle_own_device_id(puddle_storage *st, char out[17])
{
    char *data = NULL;
    size_t len = 0;
    int rc = puddle_record_get(st, "state", "device-id", &data, &len);
    if (rc == 0 && len == 16 && strspn(data, "0123456789abcdef") == 16) {
        memcpy(out, data, 17);
        free(data);
        return 0;
    }
    free(data);
    unsigned char r[8];
    if (rc < 0 || RAND_bytes(r, sizeof r) != 1)
        return -1;
    puddle_hex_encode(r, sizeof r, out);
    return puddle_record_put(st, "state", "device-id", out, 16);
}

void puddle_history_since(int days, int64_t now_ms, char out[11])
{
    out[0] = '\0';
    if (days <= 0)
        return;
    time_t t = (time_t)(now_ms / 1000 - (int64_t)(days - 1) * 86400);
    struct tm tm;
#ifdef _WIN32
    if (gmtime_s(&tm, &t) != 0)
#else
    if (!gmtime_r(&t, &tm))
#endif
        return;
    if (strftime(out, 11, "%Y-%m-%d", &tm) != 10)
        out[0] = '\0';
}

int puddle_history_covered(int mine, const int *others, size_t n)
{
    int full = mine == 0;
    for (size_t i = 0; i < n; i++)
        full = full || others[i] == 0;
    return full;
}

/* "mirrored/<kind>", keyed by the thing's id */
static void mirror_collection(char *out, size_t n, const char *kind)
{
    snprintf(out, n, "mirrored/%s", kind);
}

int puddle_own_mirrored(puddle_storage *st, const char *kind, const char *key, char out[65])
{
    char coll[32], *data;
    size_t len;
    out[0] = '\0';
    mirror_collection(coll, sizeof coll, kind);
    if (puddle_record_get(st, coll, key, &data, &len) != 0)
        return 1;
    if (len == 64) {
        memcpy(out, data, 64);
        out[64] = '\0';
    }
    free(data);
    return out[0] ? 0 : 1;
}

int puddle_own_set_mirrored(puddle_storage *st, const char *kind, const char *key, const char *hash)
{
    char coll[32];
    mirror_collection(coll, sizeof coll, kind);
    if (!hash)
        return puddle_record_remove(st, coll, key);
    return puddle_record_put(st, coll, key, hash, strlen(hash));
}

/* that one was deleted or left is a record of its own, so that nothing said about the thing itself can undo it */
static void left_key(char *out, size_t n, const char *kind, const char *key)
{
    snprintf(out, n, "%s:%s", kind, key);
}

void puddle_own_left(puddle_storage *st, const char *kind, const char *key)
{
    static const char gone[] = "{\"gone\":true}";
    char name[160];
    puddle_account *a = st ? puddle_account_of(st) : NULL;
    if (!a)
        return;
    left_key(name, sizeof name, kind, key);
    puddle_account_remove(a, kind, key);
    puddle_account_put(a, "left", name, gone, sizeof gone - 1);
    puddle_own_set_mirrored(st, kind, key, NULL);
}

int puddle_own_has_left(puddle_storage *st, const char *kind, const char *key)
{
    char name[160], *json;
    size_t len;
    puddle_account *a = puddle_account_of(st);
    left_key(name, sizeof name, kind, key);
    if (!a || puddle_account_get(a, "left", name, &json, &len) != 0)
        return 0;
    free(json);
    return 1;
}

void puddle_own_back(puddle_storage *st, const char *kind, const char *key)
{
    char name[160];
    puddle_account *a = puddle_account_of(st);
    left_key(name, sizeof name, kind, key);
    if (a)
        puddle_account_remove(a, "left", name);
}
