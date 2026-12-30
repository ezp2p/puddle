/* platform/keychain.h on Windows: DPAPI. It keeps nothing itself: it protects the key for this user on this computer, and
 * what it gives back is kept in the keyring entry (`stored`, hex). */
#include "platform/keychain.h"

#include <windows.h>
#include <dpapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int turned_off(void)
{
    const char *v = getenv("PUDDLE_NO_KEYCHAIN");
    return v && *v && strcmp(v, "0") != 0;
}

int puddle_keychain_available(void)
{
    return turned_off() ? 0 : 1;
}

int puddle_keychain_put(const char *name, const unsigned char key[32], char *stored, size_t cap)
{
    if (turned_off() || !stored)
        return -1;
    DATA_BLOB in = { 32, (BYTE *)key }, out = { 0, NULL };
    wchar_t label[128];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, label, 128);
    if (!CryptProtectData(&in, label, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return -1;
    int rc = (size_t)out.cbData * 2 + 1 <= cap ? 0 : -1;
    for (DWORD i = 0; rc == 0 && i < out.cbData; i++)
        snprintf(stored + 2 * i, 3, "%02x", out.pbData[i]);
    LocalFree(out.pbData);
    return rc;
}

int puddle_keychain_get(const char *name, const char *stored, unsigned char key[32])
{
    (void)name;
    if (turned_off())
        return -1;
    size_t n = stored ? strlen(stored) : 0;
    if (n == 0)
        return 1;
    if (n % 2)
        return -1;
    BYTE *raw = (BYTE *)malloc(n / 2);
    if (!raw)
        return -1;
    for (size_t i = 0; i < n / 2; i++) {
        unsigned v;
        if (sscanf(stored + 2 * i, "%2x", &v) != 1) {
            free(raw);
            return -1;
        }
        raw[i] = (BYTE)v;
    }
    DATA_BLOB in = { (DWORD)(n / 2), raw }, out = { 0, NULL };
    BOOL ok = CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out);
    free(raw);
    if (!ok)
        return -1;
    int rc = out.cbData == 32 ? 0 : -1;
    if (rc == 0)
        memcpy(key, out.pbData, 32);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return rc;
}

int puddle_keychain_remove(const char *name, const char *stored)
{
    (void)name, (void)stored; /* nothing is kept outside the keyring entry */
    return 0;
}
