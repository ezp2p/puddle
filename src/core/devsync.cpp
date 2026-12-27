#include "core/devsync.h"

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
