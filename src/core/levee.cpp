#include "core/levee.h"

#include "base/encoding.h"
#include "base/json.h"
#include "platform/fsutil.h"

#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static std::mutex g_mu;
static puddle_levee_state g_state;
static int g_local_only;

static int query_value(const char *q, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    for (const char *p = q; p && *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1, *e = strchr(v, '&');
            size_t n = e ? (size_t)(e - v) : strlen(v);
            if (n == 0 || n >= cap)
                return -1;
            memcpy(out, v, n);
            out[n] = '\0';
            return 0;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
    return -1;
}

int puddle_levee_link_parse(const char *text, puddle_levee_link *out)
{
    memset(out, 0, sizeof *out);
    if (!text)
        return -1;
    while (*text == ' ' || *text == '\t' || *text == '\n')
        text++;
    static const char scheme[] = "levee://";
    if (strncmp(text, scheme, sizeof scheme - 1) == 0)
        text += sizeof scheme - 1;
    else if (strstr(text, "://"))
        return -1;
    char buf[512];
    snprintf(buf, sizeof buf, "%s", text);
    size_t n = strlen(buf);
    while (n && (buf[n - 1] == ' ' || buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    char *q = strchr(buf, '?');
    if (!q)
        return -1;
    *q++ = '\0';
    char k[80];
    if (puddle_address_parse(buf, &out->address) != 0 || query_value(q, "id", out->id, sizeof out->id) != 0 ||
        query_value(q, "k", k, sizeof k) != 0 || query_value(q, "token", out->token, sizeof out->token) != 0 ||
        puddle_base32_decode(k, out->seal_key, 32) != 0 || strlen(out->id) != 52)
        return -1;
    for (const char *c = out->id; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '2' && *c <= '7')))
            return -1;
    for (const char *c = out->token; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9')))
            return -1;
    return 0;
}

#define STATE_FILE "levee.json"           /* single documents in the "state" collection */
#define DROPPED_FILE "levee-dropped.json"

int puddle_levee_load(puddle_storage *storage)
{
    puddle_levee_state st;
    memset(&st, 0, sizeof st);
    char *text = NULL;
    size_t n = 0;
    int rc = 0;
    if (storage && puddle_record_get(storage, "state", STATE_FILE, &text, &n) == 0) {
        puddle_span v;
        char addr[PUDDLE_ADDR_MAX + 8], key[64], seal[64];
        int64_t after = 0, port = 0, joined = 0;
        rc = -1;
        if (puddle_json_valid_object(text, n) && puddle_json_member(text, n, "address", &v) == 0 &&
            puddle_json_string(v, addr, sizeof addr) == 0 && puddle_address_parse(addr, &st.address) == 0 &&
            puddle_json_member(text, n, "id", &v) == 0 && puddle_json_string(v, st.id, sizeof st.id) == 0 &&
            puddle_json_member(text, n, "key", &v) == 0 && puddle_json_string(v, key, sizeof key) == 0 &&
            puddle_json_member(text, n, "seal_key", &v) == 0 && puddle_json_string(v, seal, sizeof seal) == 0) {
            size_t kl = 0, sl = 0;
            unsigned char tmp[40];
            if (puddle_base64_decode(key, tmp, sizeof tmp, &kl) == 0 && kl == 32) {
                memcpy(st.key, tmp, 32);
                if (puddle_base64_decode(seal, tmp, sizeof tmp, &sl) == 0 && sl == 32) {
                    memcpy(st.seal_key, tmp, 32);
                    rc = 1;
                }
            }
            if (puddle_json_member(text, n, "after", &v) == 0 && puddle_json_int64(v, &after) == 0 && after >= 0)
                st.after = (uint64_t)after;
            if (puddle_json_member(text, n, "turn_port", &v) == 0 && puddle_json_int64(v, &port) == 0 && port > 0 && port < 65536)
                st.turn_port = (unsigned)port;
            if (puddle_json_member(text, n, "turn_user", &v) == 0)
                puddle_json_string(v, st.turn_user, sizeof st.turn_user);
            if (puddle_json_member(text, n, "turn_pass", &v) == 0)
                puddle_json_string(v, st.turn_pass, sizeof st.turn_pass);
            if (puddle_json_member(text, n, "joined_ms", &v) == 0 && puddle_json_int64(v, &joined) == 0)
                st.joined_ms = joined;
            if (puddle_json_member(text, n, "pond_voice_direct", &v) == 0)
                st.pond_voice_direct = v.len == 4 && !memcmp(v.p, "true", 4);
        }
        st.joined = rc == 1;
    }
    free(text);
    std::lock_guard<std::mutex> g(g_mu);
    g_state = st;
    return rc;
}

/* Write `st` and make it current. g_mu held, so a save and a change of the owner's choice can't undo each other. */
static int save_locked(puddle_storage *storage, const puddle_levee_state *st)
{
    if (!storage)
        return -1;
    if (!st->joined) {
        puddle_record_remove(storage, "state", STATE_FILE);
        memset(&g_state, 0, sizeof g_state);
        return 0;
    }
    char key[64], seal[64], buf[2048];
    puddle_base64_encode(st->key, 32, key, sizeof key);
    puddle_base64_encode(st->seal_key, 32, seal, sizeof seal);
    puddle_jw w;
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_jw_object(&w);
    puddle_jw_str(&w, "address", st->address.address);
    puddle_jw_str(&w, "id", st->id);
    puddle_jw_str(&w, "key", key);
    puddle_jw_str(&w, "seal_key", seal);
    puddle_jw_num(&w, "turn_port", st->turn_port);
    puddle_jw_str(&w, "turn_user", st->turn_user);
    puddle_jw_str(&w, "turn_pass", st->turn_pass);
    puddle_jw_num(&w, "after", (int64_t)st->after);
    puddle_jw_num(&w, "joined_ms", st->joined_ms);
    puddle_jw_flag(&w, "pond_voice_direct", st->pond_voice_direct);
    puddle_jw_end_object(&w);
    size_t n = puddle_jw_finish(&w);
    if (!n || puddle_record_put(storage, "state", STATE_FILE, buf, n) != 0)
        return -1;
    g_state = *st;
    return 0;
}

int puddle_levee_save(puddle_storage *storage, const puddle_levee_state *st)
{
    std::lock_guard<std::mutex> g(g_mu);
    puddle_levee_state copy = *st;
    copy.pond_voice_direct = g_state.joined ? g_state.pond_voice_direct : 0; /* the owner's, not the worker's to change */
    return save_locked(storage, &copy);
}

int puddle_levee_set_pond_voice_direct(puddle_storage *storage, int direct)
{
    std::lock_guard<std::mutex> g(g_mu);
    if (!g_state.joined)
        return -1;
    puddle_levee_state copy = g_state;
    copy.pond_voice_direct = direct ? 1 : 0;
    return save_locked(storage, &copy);
}

int puddle_levee_current(puddle_levee_state *out)
{
    std::lock_guard<std::mutex> g(g_mu);
    if (!g_state.joined || g_local_only)
        return 0;
    if (out)
        *out = g_state;
    return 1;
}

void puddle_levee_set_local_only(int on)
{
    std::lock_guard<std::mutex> g(g_mu);
    g_local_only = on;
}

/* ---- what our Levee gave up on ---- */

static std::mutex g_dropped_mu;

static size_t dropped_read(puddle_storage *storage, puddle_levee_dropped *out, size_t max)
{
    char *text;
    size_t n;
    if (!storage || puddle_record_get(storage, "state", DROPPED_FILE, &text, &n) != 0)
        return 0;
    size_t got = 0, cur = 0;
    puddle_span items, it, v;
    if (puddle_json_valid_object(text, n) && puddle_json_member(text, n, "dropped", &items) == 0)
        while (got < max && puddle_json_array_next(items, &cur, &it) == 1) {
            puddle_levee_dropped d;
            memset(&d, 0, sizeof d);
            if (puddle_json_member(it.p, it.len, "from", &v) != 0 || puddle_json_string(v, d.from, sizeof d.from) != 0)
                continue;
            if (puddle_json_member(it.p, it.len, "target", &v) == 0)
                puddle_json_string(v, d.target, sizeof d.target);
            if (puddle_json_member(it.p, it.len, "received", &v) == 0)
                puddle_json_int64(v, &d.received);
            if (puddle_json_member(it.p, it.len, "noted", &v) == 0)
                puddle_json_int64(v, &d.noted);
            out[got++] = d;
        }
    free(text);
    return got;
}

static int dropped_write(puddle_storage *storage, const puddle_levee_dropped *l, size_t n)
{
    if (!storage)
        return -1;
    if (n == 0)
        return puddle_record_remove(storage, "state", DROPPED_FILE);
    size_t cap = n * 400 + 64;
    char *buf = (char *)malloc(cap);
    if (!buf)
        return -1;
    puddle_jw w;
    puddle_jw_init(&w, buf, cap);
    puddle_jw_object(&w);
    puddle_jw_key(&w, "dropped");
    puddle_jw_array(&w);
    for (size_t i = 0; i < n; i++) {
        puddle_jw_object(&w);
        puddle_jw_str(&w, "from", l[i].from);
        puddle_jw_str(&w, "target", l[i].target);
        puddle_jw_num(&w, "received", l[i].received);
        puddle_jw_num(&w, "noted", l[i].noted);
        puddle_jw_end_object(&w);
    }
    puddle_jw_end_array(&w);
    puddle_jw_end_object(&w);
    size_t len = puddle_jw_finish(&w);
    int rc = len ? puddle_record_put(storage, "state", DROPPED_FILE, buf, len) : -1;
    free(buf);
    return rc;
}

int puddle_levee_note_dropped(puddle_storage *storage, const char *from, const char *target, int64_t received, int64_t now_ms)
{
    std::lock_guard<std::mutex> g(g_dropped_mu);
    puddle_levee_dropped *l = (puddle_levee_dropped *)calloc(PUDDLE_LEVEE_DROPPED_MAX + 1, sizeof *l);
    if (!l)
        return -1;
    size_t n = dropped_read(storage, l, PUDDLE_LEVEE_DROPPED_MAX);
    if (n == PUDDLE_LEVEE_DROPPED_MAX) { /* the oldest goes */
        memmove(l, l + 1, (n - 1) * sizeof *l);
        n--;
    }
    snprintf(l[n].from, sizeof l[n].from, "%s", from);
    snprintf(l[n].target, sizeof l[n].target, "%s", target);
    l[n].received = received;
    l[n].noted = now_ms;
    int rc = dropped_write(storage, l, n + 1);
    free(l);
    return rc;
}

size_t puddle_levee_dropped_list(puddle_storage *storage, puddle_levee_dropped *out, size_t max)
{
    std::lock_guard<std::mutex> g(g_dropped_mu);
    return dropped_read(storage, out, max);
}

int puddle_levee_dropped_clear(puddle_storage *storage)
{
    if (!storage)
        return -1;
    std::lock_guard<std::mutex> g(g_dropped_mu);
    return puddle_record_remove(storage, "state", DROPPED_FILE);
}
