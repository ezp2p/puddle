#include "core/link.h"

#include "core/levee.h"

#include "core/config.h"
#include "base/encoding.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

static void seterr(char *err, size_t n, const char *msg)
{
    if (err && n)
        snprintf(err, n, "%s", msg);
}

static int base32_char(char c) { return (c >= 'a' && c <= 'z') || (c >= '2' && c <= '7'); }

int puddle_id_valid(const char *s)
{
    if (!s || strlen(s) != PUDDLE_USER_ID_LEN)
        return 0;
    for (size_t i = 0; i < PUDDLE_USER_ID_LEN; i++)
        if (!base32_char(s[i]))
            return 0;
    /* 52 characters carry 260 bits for a 256-bit hash, so the last one holds a single bit: only 'a' or 'q'.
     * Anything else is a second spelling of some id, and an id has to have exactly one. */
    return s[PUDDLE_USER_ID_LEN - 1] == 'a' || s[PUDDLE_USER_ID_LEN - 1] == 'q';
}

int puddle_invite_token_valid(const char *s)
{
    if (!s || strlen(s) != PUDDLE_INVITE_TOKEN_LEN)
        return 0;
    for (size_t i = 0; i < PUDDLE_INVITE_TOKEN_LEN; i++)
        if (!base32_char(s[i]))
            return 0;
    return 1;
}

/* A Puddle address (`pond` 0) or a Pond invite (`pond` 1: an invite is needed). The scheme may be left off either. */
static int parse_link(const char *text, int pond, puddle_link *out, char *err, size_t errlen)
{
    const char *SCHEME = pond ? "pond://" : "puddle://";
    size_t scheme_len = strlen(SCHEME);
    if (!text || strlen(text) > 400) {
        seterr(err, errlen, "that is not an address");
        return -1;
    }
    for (const char *c = text; *c; c++)
        if ((unsigned char)*c <= ' ' || (unsigned char)*c >= 0x7f) {
            seterr(err, errlen, "an address has no spaces or special characters");
            return -1;
        }
    const char *a = text;
    if (strncmp(a, SCHEME, scheme_len) == 0) {
        a += scheme_len;
    } else if (pond && strstr(a, "://")) {
        seterr(err, errlen, "that is not a Pond invite");
        return -1;
    } else if (strncmp(a, "pond://", 7) == 0) {
        seterr(err, errlen, "that is a Pond invite: join it with the + under the Ponds");
        return -1;
    } else if (strstr(a, "://")) {
        seterr(err, errlen, "that is not a Puddle address");
        return -1;
    }
    const char *q = strchr(a, '?');
    char addr[PUDDLE_ADDR_MAX + 8];
    size_t al = q ? (size_t)(q - a) : strlen(a);
    if (al > 0 && a[al - 1] == '/' && !q)
        al--; /* a trailing slash is harmless */
    if (al == 0 || al >= PUDDLE_ADDR_MAX || memchr(a, '@', al) || memchr(a, '/', al) || memchr(a, '#', al)) {
        seterr(err, errlen, "that address is not valid; it should look like host or host:port");
        return -1;
    }
    memcpy(addr, a, al);
    addr[al] = '\0';

    puddle_link l;
    memset(&l, 0, sizeof l);
    if (puddle_address_parse(addr, &l.address) != 0) {
        seterr(err, errlen, "that address is not valid; it should look like host or host:port");
        return -1;
    }
    if (q) { /* `invite=` and `k=`, each at most once, in either order */
        const char *v = q + 1;
        size_t ql = strlen(v);
        if (ql > 0 && v[ql - 1] == '/')
            ql--;
        std::string query(v, ql);
        size_t at = 0;
        while (at <= query.size()) {
            size_t amp = query.find('&', at);
            std::string part = query.substr(at, amp == std::string::npos ? std::string::npos : amp - at);
            if (!part.compare(0, 7, "invite=") && !l.invite[0]) {
                std::string tok = part.substr(7);
                if (tok.size() != PUDDLE_INVITE_TOKEN_LEN) {
                    seterr(err, errlen, "that invite is not valid");
                    return -1;
                }
                memcpy(l.invite, tok.c_str(), tok.size() + 1);
                if (!puddle_invite_token_valid(l.invite)) {
                    seterr(err, errlen, "that invite is not valid");
                    return -1;
                }
            } else if (!part.compare(0, 2, "k=") && !l.has_key) {
                if (puddle_base32_decode(part.c_str() + 2, l.key, 32) != 0) {
                    seterr(err, errlen, "the key in that link is not valid; copy the whole link");
                    return -1;
                }
                l.has_key = 1;
            } else {
                seterr(err, errlen, "an address can carry only ?k= and &invite=");
                return -1;
            }
            if (amp == std::string::npos)
                break;
            at = amp + 1;
        }
    }
    if (pond && !l.invite[0]) {
        seterr(err, errlen, "that Pond link has no invite in it");
        return -1;
    }
    if (pond && !l.has_key) { /* what the join is sealed to (spec/09): invites made before it don't carry one */
        seterr(err, errlen, "that Pond invite is an old kind, without the Pond's key: ask for a new one");
        return -1;
    }
    *out = l;
    return 0;
}

int puddle_link_parse(const char *text, puddle_link *out, char *err, size_t errlen)
{
    return parse_link(text, 0, out, err, errlen);
}

int puddle_pond_link_parse(const char *text, puddle_link *out, char *err, size_t errlen)
{
    return parse_link(text, 1, out, err, errlen);
}

int puddle_link_format(const char *address, const unsigned char *key, const char *invite, char *out, size_t cap)
{
    char shown[PUDDLE_ADDR_MAX];
    snprintf(shown, sizeof shown, "%s", address);
    size_t n = strlen(shown);
    char def[8];
    snprintf(def, sizeof def, ":%u", PUDDLE_DEFAULT_PORT);
    size_t dl = strlen(def);
    if (n > dl && !strcmp(shown + n - dl, def))
        shown[n - dl] = '\0'; /* the port everyone assumes is not written */
    char k[PUDDLE_LINK_KEY_LEN + 1] = "";
    if (key && !puddle_base32_encode(key, 32, k, sizeof k))
        return -1;
    int has_invite = invite && *invite;
    int w = snprintf(out, cap, "%s%s%s%s%s%s", shown, k[0] || has_invite ? "?" : "", k[0] ? "k=" : "", k,
                     k[0] && has_invite ? "&" : "", has_invite ? "invite=" : "");
    if (w > 0 && (size_t)w < cap && has_invite)
        w = snprintf(out + w, cap - (size_t)w, "%s", invite) + w;
    return w > 0 && (size_t)w < cap ? 0 : -1;
}

/* ---- this Puddle's own address ---- */

int puddle_my_address(const puddle_config *cfg, char *out, size_t cap)
{
    char where[PUDDLE_ADDR_MAX];
    puddle_levee_state lv;
    if (puddle_levee_current(&lv)) { /* behind a Levee, its address is ours (spec/06) */
        if (strlen(lv.address.address) >= cap)
            return 0;
        memcpy(out, lv.address.address, strlen(lv.address.address) + 1);
        return 1;
    }
    if (cfg->advertise[0]) {
        snprintf(where, sizeof where, "%s", cfg->advertise);
    } else if (!strcmp(cfg->address, "::") || !strcmp(cfg->address, "0.0.0.0")) {
        return 0;
    } else if (strchr(cfg->address, ':')) {
        snprintf(where, sizeof where, "[%s]:%u", cfg->address, cfg->port);
    } else {
        snprintf(where, sizeof where, "%s:%u", cfg->address, cfg->port);
    }
    puddle_address a;
    if (puddle_address_parse(where, &a) != 0 || strlen(a.address) >= cap)
        return 0;
    memcpy(out, a.address, strlen(a.address) + 1);
    return 1;
}

int puddle_make_link(const puddle_config *cfg, puddle_identity *me, const char *invite, char *out, size_t cap)
{
    char where[PUDDLE_ADDR_MAX];
    unsigned char enc[32];
    if (me)
        puddle_identity_public(me, NULL, enc, NULL);
    return puddle_my_address(cfg, where, sizeof where) && puddle_link_format(where, me ? enc : NULL, invite, out, cap) == 0;
}
