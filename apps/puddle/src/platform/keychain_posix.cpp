/* platform/keychain.h on macOS (the Keychain, Security.framework) and Linux (the Secret Service, through libsecret when it is
 * built with it; none otherwise). */
#include "platform/keychain.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int turned_off(void)
{
    const char *v = getenv("PUDDLE_NO_KEYCHAIN");
    return v && *v && strcmp(v, "0") != 0;
}

static const char kService[] = "org.ezp2p.puddle";

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

static CFMutableDictionaryRef query_for(const char *name)
{
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef service = CFStringCreateWithCString(NULL, kService, kCFStringEncodingUTF8);
    CFStringRef account = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, service);
    CFDictionarySetValue(q, kSecAttrAccount, account);
    CFRelease(service);
    CFRelease(account);
    return q;
}

int puddle_keychain_available(void)
{
    return turned_off() ? 0 : 1;
}

int puddle_keychain_put(const char *name, const unsigned char key[32], char *stored, size_t cap)
{
    if (turned_off())
        return -1;
    if (stored && cap)
        stored[0] = '\0';
    puddle_keychain_remove(name, NULL);
    CFMutableDictionaryRef q = query_for(name);
    CFDataRef data = CFDataCreate(NULL, key, 32);
    CFDictionarySetValue(q, kSecValueData, data);
    CFDictionarySetValue(q, kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
    OSStatus st = SecItemAdd(q, NULL);
    CFRelease(data);
    CFRelease(q);
    return st == errSecSuccess ? 0 : -1;
}

int puddle_keychain_get(const char *name, const char *stored, unsigned char key[32])
{
    (void)stored;
    if (turned_off())
        return -1;
    CFMutableDictionaryRef q = query_for(name);
    CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef out = NULL;
    OSStatus st = SecItemCopyMatching(q, &out);
    CFRelease(q);
    if (st == errSecItemNotFound)
        return 1;
    if (st != errSecSuccess || !out)
        return -1;
    int rc = -1;
    if (CFGetTypeID(out) == CFDataGetTypeID() && CFDataGetLength((CFDataRef)out) == 32) {
        memcpy(key, CFDataGetBytePtr((CFDataRef)out), 32);
        rc = 0;
    }
    CFRelease(out);
    return rc;
}

int puddle_keychain_remove(const char *name, const char *stored)
{
    (void)stored;
    if (turned_off())
        return 0;
    CFMutableDictionaryRef q = query_for(name);
    OSStatus st = SecItemDelete(q);
    CFRelease(q);
    return st == errSecSuccess || st == errSecItemNotFound ? 0 : -1;
}

#elif defined(PUDDLE_HAVE_LIBSECRET)

#include <libsecret/secret.h>

static const SecretSchema *schema(void)
{
    static SecretSchema s;
    static int made;
    if (!made) { /* filled by hand: the struct has reserved fields an initializer would have to name */
        memset(&s, 0, sizeof s);
        s.name = kService;
        s.flags = SECRET_SCHEMA_NONE;
        s.attributes[0].name = "entry";
        s.attributes[0].type = SECRET_SCHEMA_ATTRIBUTE_STRING;
        made = 1;
    }
    return &s;
}

static void hex(const unsigned char *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++)
        snprintf(out + 2 * i, 3, "%02x", b[i]);
}

int puddle_keychain_available(void)
{
    if (turned_off() || !getenv("DBUS_SESSION_BUS_ADDRESS"))
        return 0;
    GError *e = NULL;
    SecretService *svc = secret_service_get_sync(SECRET_SERVICE_NONE, NULL, &e);
    if (e)
        g_error_free(e);
    if (!svc)
        return 0;
    g_object_unref(svc);
    return 1;
}

int puddle_keychain_put(const char *name, const unsigned char key[32], char *stored, size_t cap)
{
    if (turned_off())
        return -1;
    if (stored && cap)
        stored[0] = '\0';
    char text[65];
    hex(key, 32, text);
    char label[200];
    snprintf(label, sizeof label, "Puddle: the key that unlocks its history (%s)", name);
    GError *e = NULL;
    gboolean ok = secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, label, text, NULL, &e, "entry", name, NULL);
    memset(text, 0, sizeof text);
    if (e)
        g_error_free(e);
    return ok ? 0 : -1;
}

int puddle_keychain_get(const char *name, const char *stored, unsigned char key[32])
{
    (void)stored;
    if (turned_off())
        return -1;
    GError *e = NULL;
    gchar *text = secret_password_lookup_sync(schema(), NULL, &e, "entry", name, NULL);
    if (e) {
        g_error_free(e);
        if (text)
            secret_password_free(text);
        return -1;
    }
    if (!text)
        return 1;
    int rc = strlen(text) == 64 ? 0 : -1;
    for (int i = 0; rc == 0 && i < 32; i++) {
        unsigned v;
        if (sscanf(text + 2 * i, "%2x", &v) != 1)
            rc = -1;
        key[i] = (unsigned char)v;
    }
    secret_password_free(text);
    return rc;
}

int puddle_keychain_remove(const char *name, const char *stored)
{
    (void)stored;
    if (turned_off())
        return 0;
    GError *e = NULL;
    secret_password_clear_sync(schema(), NULL, &e, "entry", name, NULL);
    if (e) {
        g_error_free(e);
        return -1;
    }
    return 0;
}

#else /* no keychain this build can use */

int puddle_keychain_available(void) { return 0; }
int puddle_keychain_put(const char *name, const unsigned char key[32], char *stored, size_t cap)
{
    (void)name, (void)key, (void)stored, (void)cap;
    return -1;
}
int puddle_keychain_get(const char *name, const char *stored, unsigned char key[32])
{
    (void)name, (void)stored, (void)key;
    return -1;
}
int puddle_keychain_remove(const char *name, const char *stored)
{
    (void)name, (void)stored;
    return 0;
}

#endif
