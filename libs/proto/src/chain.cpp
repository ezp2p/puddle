/* Key chains (spec/01): one record per line, each following the one before. */

#include "puddle_proto.h"
#include "json.h"

#include <openssl/crypto.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_CHAIN_BYTES (4u << 20)
#define MAX_CHAIN_RECORDS 10000

static int cfail(char *err, size_t errlen, size_t line, const char *what)
{
    if (err && errlen)
        snprintf(err, errlen, "identity chain record %zu: %s", line, what);
    return -1;
}

static int get_key(const char *rec, size_t len, const char *name, unsigned char out[32])
{
    pp_span v;
    char text[64];
    size_t n = 0;
    unsigned char tmp[40];
    if (pp_json_member(rec, len, name, &v) != 0 || pp_json_string(v, text, sizeof text) != 0 ||
        pp_base64_decode(text, tmp, sizeof tmp, &n) != 0 || n != 32)
        return -1;
    memcpy(out, tmp, 32);
    return 0;
}

static int get_hex64(const char *rec, size_t len, const char *name, char out[65])
{
    pp_span v;
    unsigned char raw[32];
    if (pp_json_member(rec, len, name, &v) != 0 || pp_json_string(v, out, 65) != 0 || pp_hex_decode(out, raw, 32) != 0)
        return -1;
    return 0;
}

static int get_sig(const char *line, size_t len, const char *name, unsigned char out[64])
{
    pp_span v;
    char text[100];
    size_t n = 0;
    unsigned char tmp[72];
    if (pp_json_member(line, len, name, &v) != 0 || pp_json_string(v, text, sizeof text) != 0 ||
        pp_base64_decode(text, tmp, sizeof tmp, &n) != 0 || n != 64)
        return -1;
    memcpy(out, tmp, 64);
    return 0;
}

int pp_chain_verify(const char *text, size_t len, const char *expected_id, pp_chain_head *out, char *err, size_t errlen)
{
    if (!text || len == 0 || len > MAX_CHAIN_BYTES)
        return cfail(err, errlen, 0, "empty or too large");

    pp_chain_head h;
    memset(&h, 0, sizeof h);
    size_t count = 0, pos = 0;

    while (pos < len) {
        const char *line = text + pos;
        const char *nl = (const char *)memchr(line, '\n', len - pos);
        size_t ll = nl ? (size_t)(nl - line) : len - pos;
        pos += ll + (nl ? 1 : 0);
        if (ll == 0)
            continue;
        if (++count > MAX_CHAIN_RECORDS)
            return cfail(err, errlen, count, "too many records");

        pp_span rv;
        char type[32];
        unsigned char sig[64];
        int64_t seq;
        if (!pp_json_valid_object(line, ll) || pp_json_member(line, ll, "record", &rv) != 0 || rv.len == 0 || rv.p[0] != '{' ||
            get_sig(line, ll, "sig", sig) != 0)
            return cfail(err, errlen, count, "malformed");

        const char *rec = rv.p;
        size_t rl = rv.len;
        pp_span t;
        if (pp_json_member(rec, rl, "type", &t) != 0 || pp_json_string(t, type, sizeof type) != 0 ||
            pp_json_member(rec, rl, "seq", &t) != 0 || pp_json_int64(t, &seq) != 0)
            return cfail(err, errlen, count, "missing type or seq");

        unsigned char sp[32], ep[32];
        char next[65];
        if (get_key(rec, rl, "signing", sp) != 0 || get_key(rec, rl, "encryption", ep) != 0 || get_hex64(rec, rl, "next", next) != 0)
            return cfail(err, errlen, count, "bad keys or commitment");

        if (count == 1) {
            if (strcmp(type, "identity.inception") != 0 || seq != 0)
                return cfail(err, errlen, count, "the chain must start with an inception record");
            unsigned char commit_raw[32];
            pp_hex_decode(next, commit_raw, 32);
            pp_user_id(sp, commit_raw, h.id);
            if (expected_id && strcmp(expected_id, h.id) != 0)
                return cfail(err, errlen, count, "this chain belongs to a different id");
            if (!pp_ed25519_verify(sp, rec, rl, sig))
                return cfail(err, errlen, count, "bad signature");
        } else {
            char prev[65], roll_hash[65];
            unsigned char roll_pub[32], sig_roll[64], sig_prev[64];
            if (strcmp(type, "identity.rotate") != 0 || seq < 0 || (uint64_t)seq != h.seq + 1)
                return cfail(err, errlen, count, "out of order");
            if (get_hex64(rec, rl, "prev", prev) != 0 || strcmp(prev, h.head_hash) != 0)
                return cfail(err, errlen, count, "does not follow the previous record");
            if (get_key(rec, rl, "roll", roll_pub) != 0 || get_sig(line, ll, "sig_roll", sig_roll) != 0 ||
                get_sig(line, ll, "sig_prev", sig_prev) != 0)
                return cfail(err, errlen, count, "malformed");
            pp_sha256_hex(roll_pub, 32, roll_hash);
            if (strcmp(roll_hash, h.next) != 0)
                return cfail(err, errlen, count, "the roll key is not the one the previous record committed to");
            if (!pp_ed25519_verify(roll_pub, rec, rl, sig_roll))
                return cfail(err, errlen, count, "bad signature from the roll key");
            if (!pp_ed25519_verify(sp, rec, rl, sig))
                return cfail(err, errlen, count, "bad signature from the new key");
            if (!pp_ed25519_verify(h.sign_pub, rec, rl, sig_prev))
                return cfail(err, errlen, count, "bad signature from the previous key");
        }

        h.seq = (uint64_t)seq;
        memcpy(h.sign_pub, sp, 32);
        memcpy(h.enc_pub, ep, 32);
        memcpy(h.next, next, 65);
        pp_sha256_hex(rec, rl, h.head_hash);
    }
    if (count == 0)
        return cfail(err, errlen, 0, "empty");
    *out = h;
    return 0;
}

/* ------------------------------------------------------------------ a Pond's key chain (spec/05, "Keys") */

#define MAX_POND_RECORDS 64

static int pfail(char *err, size_t errlen, size_t line, const char *what)
{
    if (err && errlen)
        snprintf(err, errlen, "Pond key chain record %zu: %s", line, what);
    return -1;
}

int pp_pond_chain_verify(const char *text, size_t len, const char *expected_id, pp_pond_head *out, char *err, size_t errlen)
{
    if (!text || len == 0 || len > PP_POND_CHAIN_MAX || text[len - 1] != '\n')
        return pfail(err, errlen, 0, "empty, too large or cut short");
    pp_pond_head h;
    memset(&h, 0, sizeof h);
    size_t count = 0, pos = 0;
    while (pos < len) {
        const char *line = text + pos;
        size_t ll = (size_t)((const char *)memchr(line, '\n', len - pos) - line);
        pos += ll + 1;
        if (++count > MAX_POND_RECORDS)
            return pfail(err, errlen, count, "too many records");
        pp_span rv, t;
        char type[32], pond[PP_ID_LEN + 1], backup[65];
        unsigned char sig[64], sp[32], ep[32];
        int64_t seq;
        if (!pp_json_valid_object(line, ll) || pp_json_member(line, ll, "record", &rv) != 0 || rv.len == 0 || rv.p[0] != '{' ||
            get_sig(line, ll, "sig", sig) != 0)
            return pfail(err, errlen, count, "malformed");
        const char *rec = rv.p;
        size_t rl = rv.len;
        if (pp_json_member(rec, rl, "type", &t) != 0 || pp_json_string(t, type, sizeof type) != 0 ||
            pp_json_member(rec, rl, "pond", &t) != 0 || pp_json_string(t, pond, sizeof pond) != 0 ||
            pp_json_member(rec, rl, "seq", &t) != 0 || pp_json_int64(t, &seq) != 0)
            return pfail(err, errlen, count, "missing type, pond or seq");
        if (get_key(rec, rl, "signing", sp) != 0 || get_key(rec, rl, "sealing", ep) != 0 || get_hex64(rec, rl, "backup", backup) != 0)
            return pfail(err, errlen, count, "bad keys or commitment");
        if (count == 1) {
            if (strcmp(type, "pond.inception") != 0 || seq != 0)
                return pfail(err, errlen, count, "the chain must start with an inception record");
            pp_key_id_b32(PP_LABEL_POND, sp, h.id);
            if (expected_id && strcmp(expected_id, h.id) != 0)
                return pfail(err, errlen, count, "this chain belongs to a different Pond");
        } else {
            char prev[65], backup_hash[65];
            unsigned char backup_pub[32], sig_backup[64], sig_prev[64];
            if (strcmp(type, "pond.rotate") != 0 || seq < 0 || (uint64_t)seq != h.seq + 1)
                return pfail(err, errlen, count, "out of order");
            if (get_hex64(rec, rl, "prev", prev) != 0 || strcmp(prev, h.head_hash) != 0)
                return pfail(err, errlen, count, "does not follow the previous record");
            if (get_key(rec, rl, "backup_key", backup_pub) != 0 || get_sig(line, ll, "sig_backup", sig_backup) != 0 ||
                get_sig(line, ll, "sig_prev", sig_prev) != 0)
                return pfail(err, errlen, count, "malformed");
            pp_sha256_hex(backup_pub, 32, backup_hash);
            if (strcmp(backup_hash, h.backup) != 0)
                return pfail(err, errlen, count, "the backup key is not the one the previous record committed to");
            if (!pp_ed25519_verify(backup_pub, rec, rl, sig_backup))
                return pfail(err, errlen, count, "bad signature from the backup key");
            if (!pp_ed25519_verify(h.sign_pub, rec, rl, sig_prev))
                return pfail(err, errlen, count, "bad signature from the previous key");
        }
        if (strcmp(pond, h.id) != 0)
            return pfail(err, errlen, count, "names a different Pond");
        if (!pp_ed25519_verify(sp, rec, rl, sig))
            return pfail(err, errlen, count, "bad signature from its own key");
        h.seq = (uint64_t)seq;
        memcpy(h.sign_pub, sp, 32);
        memcpy(h.seal_pub, ep, 32);
        memcpy(h.backup, backup, 65);
        pp_sha256_hex(rec, rl, h.head_hash);
    }
    *out = h;
    return 0;
}

int pp_pond_chain_extends(const char *kept, size_t kept_len, const char *now, size_t now_len)
{
    return kept_len > 0 && now_len >= kept_len && kept[kept_len - 1] == '\n' && memcmp(kept, now, kept_len) == 0;
}

int pp_pond_chain_seal_kid(const char *text, size_t len, const char *kid)
{
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(text + pos, '\n', len - pos);
        size_t ll = nl ? (size_t)(nl - (text + pos)) : len - pos;
        pp_span rv;
        unsigned char ep[32];
        char have[65];
        if (pp_json_member(text + pos, ll, "record", &rv) == 0 && get_key(rv.p, rv.len, "sealing", ep) == 0) {
            pp_key_id(ep, have);
            if (strcmp(have, kid) == 0)
                return 1;
        }
        pos += ll + 1;
    }
    return 0;
}

static int b64_32(const unsigned char in[32], char out[48])
{
    return pp_base64_encode(in, 32, out, 48) ? 0 : -1;
}

static int b64_sig(const unsigned char seed[32], const char *rec, size_t len, char out[92])
{
    unsigned char sig[64];
    return pp_ed25519_sign(seed, rec, len, sig) == 0 && pp_base64_encode(sig, 64, out, 92) ? 0 : -1;
}

/* the public keys a Pond's seed gives, as a record says them */
static int seed_keys(const unsigned char seed[32], unsigned char pub[32], char signing[48], char sealing[48])
{
    unsigned char sk[32], pk[32];
    int rc = pp_ed25519_public(seed, pub) == 0 && pp_seal_key_from_seed(seed, PP_SEAL_INFO_POND, sk, pk) == 0 &&
                     b64_32(pub, signing) == 0 && b64_32(pk, sealing) == 0
                 ? 0
                 : -1;
    OPENSSL_cleanse(sk, sizeof sk);
    return rc;
}

size_t pp_pond_chain_start(const unsigned char seed[32], const unsigned char backup_pub[32], char *out, size_t cap)
{
    unsigned char pub[32];
    char signing[48], sealing[48], id[PP_ID_LEN + 1], commit[65], rec[PP_POND_RECORD_MAX], sig[92];
    if (seed_keys(seed, pub, signing, sealing) != 0)
        return 0;
    pp_key_id_b32(PP_LABEL_POND, pub, id);
    pp_sha256_hex(backup_pub, 32, commit);
    int n = snprintf(rec, sizeof rec, "{\"type\":\"pond.inception\",\"pond\":\"%s\",\"seq\":0,\"signing\":\"%s\",\"sealing\":\"%s\",\"backup\":\"%s\"}", id,
                     signing, sealing, commit);
    if (n <= 0 || (size_t)n >= sizeof rec || b64_sig(seed, rec, (size_t)n, sig) != 0)
        return 0;
    n = snprintf(out, cap, "{\"record\":%s,\"sig\":\"%s\"}\n", rec, sig);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

size_t pp_pond_chain_next(const char *text, size_t len, const unsigned char seed[32], const unsigned char new_seed[32],
                          const unsigned char backup_seed[32], const unsigned char next_backup_pub[32], char *out, size_t cap)
{
    pp_pond_head h;
    unsigned char old_pub[32], pub[32], backup_pub[32];
    char signing[48], sealing[48], backup_key[48], commit[65], used[65], rec[PP_POND_RECORD_MAX], sig[92], sig_prev[92], sig_backup[92];
    if (pp_pond_chain_verify(text, len, NULL, &h, NULL, 0) != 0 || pp_ed25519_public(seed, old_pub) != 0 ||
        memcmp(old_pub, h.sign_pub, 32) != 0 || seed_keys(new_seed, pub, signing, sealing) != 0 ||
        pp_ed25519_public(backup_seed, backup_pub) != 0 || b64_32(backup_pub, backup_key) != 0)
        return 0;
    pp_sha256_hex(backup_pub, 32, used);
    if (strcmp(used, h.backup) != 0)
        return 0; /* not this Pond's backup key */
    pp_sha256_hex(next_backup_pub, 32, commit);
    int n = snprintf(rec, sizeof rec,
                     "{\"type\":\"pond.rotate\",\"pond\":\"%s\",\"seq\":%llu,\"prev\":\"%s\",\"signing\":\"%s\",\"sealing\":\"%s\",\"backup_key\":\"%s\","
                     "\"backup\":\"%s\"}",
                     h.id, (unsigned long long)h.seq + 1, h.head_hash, signing, sealing, backup_key, commit);
    if (n <= 0 || (size_t)n >= sizeof rec || b64_sig(new_seed, rec, (size_t)n, sig) != 0 || b64_sig(seed, rec, (size_t)n, sig_prev) != 0 ||
        b64_sig(backup_seed, rec, (size_t)n, sig_backup) != 0)
        return 0;
    n = snprintf(out, cap, "{\"record\":%s,\"sig\":\"%s\",\"sig_prev\":\"%s\",\"sig_backup\":\"%s\"}\n", rec, sig, sig_prev, sig_backup);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
