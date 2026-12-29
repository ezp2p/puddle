/* What a Puddle keeps of a Pond (core/ponds): here, editing and deleting messages (protocol 14; docs/ponds.md, "Editing and
 * deleting"), and replies, reactions and mentions (protocol 15). The events `message_edited` and `message_deleted` change what is kept, an edit of ours or a deletion is kept at once,
 * and the message log is cleaned before the owner sees it. The rest of following a Pond is tested against a real one, in the
 * pond repository's e2e_test. */

#include "core/ponds.h"

#include "base/encoding.h"
#include "base/hash.h"

#include <puddle_proto.h>

#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int rm_cb(const char *p, const struct stat *sb, int t, struct FTW *f) { (void)sb; (void)t; (void)f; remove(p); return 0; }

static char buf[1 << 16];

/* The channel's messages as the owner's routes write them (from what is kept) */
static const char *kept(puddle_ponds *p, const char *pond)
{
    puddle_jw w;
    puddle_jw_init(&w, buf, sizeof buf);
    if (puddle_ponds_write_messages(p, pond, 1, 0, 50, &w, NULL) != 0)
        return "";
    size_t n = puddle_jw_finish(&w);
    buf[n] = '\0';
    return buf;
}

static int events(puddle_ponds *p, const char *pond, const char *list, int cursor)
{
    char json[8192];
    snprintf(json, sizeof json, "{\"events\":[%s],\"cursor\":%d}", list, cursor);
    return puddle_ponds_events(p, pond, json, strlen(json));
}

int main(void)
{
    char root[] = "/tmp/ponds_test.XXXXXX";
    if (!mkdtemp(root))
        return 2;
    char err[256];
    puddle_ponds *p = puddle_ponds_open(root, NULL, err, sizeof err);
    CHECK(p != NULL);
    if (!p)
        return 1;

    /* a Pond: its key, whose hash is its id, and its sealing key, as an invite names it */
    unsigned char key[32], seal[32], h[32];
    for (int i = 0; i < 32; i++)
        key[i] = (unsigned char)(i * 7 + 1), seal[i] = (unsigned char)(i * 3 + 2);
    char key_hex[65], seal_hex[65], id[64], pond[PUDDLE_USER_ID_LEN + 1];
    puddle_hex_encode(key, 32, key_hex);
    puddle_hex_encode(seal, 32, seal_hex);
    puddle_sha256(key, 32, h);
    puddle_base32_encode(h, 32, id, sizeof id);
    const char *me = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", *them = "qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq";
    char info[2048];
    snprintf(info, sizeof info,
             "{\"pond\":{\"id\":\"%s\",\"key\":\"%s\",\"seal_key\":\"%s\",\"name\":\"Lily Pad\",\"description\":\"\"},\"protocol\":14,"
             "\"features\":[\"files\",\"message_edits\"],\"cursor\":0,\"me\":{\"id\":\"%s\",\"profile\":null,\"joined\":1,\"role\":\"member\"},"
             "\"channels\":[{\"id\":1,\"name\":\"general\",\"topic\":\"\",\"position\":0}]}",
             id, key_hex, seal_hex, me);
    puddle_address addr;
    memset(&addr, 0, sizeof addr);
    snprintf(addr.address, sizeof addr.address, "127.0.0.1:1");
    CHECK(puddle_ponds_add(p, &addr, seal, info, strlen(info), pond) == 0);
    CHECK(puddle_ponds_has_feature(p, pond, "message_edits"));

    /* a voice channel's choice of voice server, and the servers a Pond lists (feature voice_servers) */
    char voiced[2048];
    snprintf(voiced, sizeof voiced,
             "{\"pond\":{\"id\":\"%s\",\"key\":\"%s\",\"seal_key\":\"%s\",\"name\":\"Lily Pad\",\"description\":\"\"},\"protocol\":14,"
             "\"features\":[\"files\",\"message_edits\",\"voice\",\"voice_servers\"],\"cursor\":0,\"me\":{\"id\":\"%s\",\"profile\":null,\"joined\":1,\"role\":\"member\"},"
             "\"voice_servers\":[{\"id\":\"pond\",\"address\":\"\",\"location\":\"AU-WA\"}],"
             "\"channels\":[{\"id\":1,\"name\":\"general\",\"topic\":\"\",\"position\":0},"
             "{\"id\":2,\"name\":\"lounge\",\"topic\":\"\",\"position\":1,\"kind\":\"voice\",\"voice_server\":\"AU\"}]}",
             id, key_hex, seal_hex, me);
    CHECK(puddle_ponds_info(p, pond, voiced, strlen(voiced), 0) == 0);
    {
        static char out[16384];
        puddle_jw w;
        puddle_jw_init(&w, out, sizeof out);
        CHECK(puddle_ponds_write_one(p, pond, &w) == 0);
        out[puddle_jw_finish(&w)] = '\0';
        CHECK(strstr(out, "\"voice_server\":\"AU\""));
        CHECK(strstr(out, "\"voice_servers\":[{\"id\":\"pond\",\"address\":\"\",\"location\":\"AU-WA\"}]"));
    }

    /* the newest messages, newest first as the Pond gives them */
    const char *file = "{\"id\":\"" "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef" "\",\"name\":\"frog.png\",\"mime\":\"image/png\",\"size\":10}";
    char page[4096];
    snprintf(page, sizeof page,
             "{\"messages\":[{\"id\":3,\"channel\":1,\"author\":\"%s\",\"text\":\"third\",\"ts\":30},"
             "{\"id\":2,\"channel\":1,\"author\":\"%s\",\"text\":\"teh frogs\",\"ts\":20,\"files\":[%s]},"
             "{\"id\":1,\"channel\":1,\"author\":\"%s\",\"text\":\"first\",\"ts\":10}]}",
             them, me, file, them);
    CHECK(puddle_ponds_history(p, pond, 1, 0, page, strlen(page), 50) == 0);
    CHECK(strstr(kept(p, pond), "teh frogs") && strstr(kept(p, pond), "frog.png") && !strstr(kept(p, pond), "\"edited\""));

    /* an edit, as an event: the message as it reads now takes the place of what is kept, with when */
    char ev[2048];
    snprintf(ev, sizeof ev, "{\"id\":5,\"kind\":\"message_edited\",\"data\":{\"id\":2,\"channel\":1,\"author\":\"%s\",\"text\":\"the frogs\",\"ts\":20,\"edited\":25}}", me);
    CHECK(events(p, pond, ev, 5) == 0);
    CHECK(strstr(kept(p, pond), "\"text\":\"the frogs\",\"ts\":20,\"edited\":25") && !strstr(kept(p, pond), "frog.png"));
    /* one that says another author wrote it changes nothing; nor one of a message not kept */
    snprintf(ev, sizeof ev, "{\"id\":6,\"kind\":\"message_edited\",\"data\":{\"id\":2,\"channel\":1,\"author\":\"%s\",\"text\":\"forged\",\"ts\":20,\"edited\":26}},"
                            "{\"id\":7,\"kind\":\"message_edited\",\"data\":{\"id\":99,\"channel\":1,\"author\":\"%s\",\"text\":\"new\",\"ts\":40,\"edited\":41}}", them, them);
    CHECK(events(p, pond, ev, 7) == 0);
    CHECK(!strstr(kept(p, pond), "forged") && !strstr(kept(p, pond), "\"id\":99"));

    /* a deletion: no longer kept, here or after opening again */
    CHECK(events(p, pond, "{\"id\":8,\"kind\":\"message_deleted\",\"data\":{\"id\":3,\"channel\":1}},"
                          "{\"id\":9,\"kind\":\"message_deleted\",\"data\":{\"id\":42,\"channel\":1}}", 9) == 0);
    CHECK(!strstr(kept(p, pond), "third") && strstr(kept(p, pond), "first"));

    /* ours, kept at once from the Pond's answer */
    snprintf(ev, sizeof ev, "{\"id\":2,\"channel\":1,\"author\":\"%s\",\"text\":\"the frogs!\",\"ts\":20,\"edited\":30}", me);
    CHECK(puddle_ponds_edited(p, pond, ev, strlen(ev)) == 0);
    CHECK(strstr(kept(p, pond), "the frogs!"));
    CHECK(puddle_ponds_deleted(p, pond, 1, 1) == 0 && !strstr(kept(p, pond), "first"));
    CHECK(puddle_ponds_deleted(p, pond, 7, 1) == -1); /* no such channel */
    puddle_ponds_close(p);
    p = puddle_ponds_open(root, NULL, err, sizeof err);
    CHECK(p && strstr(kept(p, pond), "the frogs!") && strstr(kept(p, pond), "\"edited\":30") && !strstr(kept(p, pond), "first") &&
          !strstr(kept(p, pond), "third"));

    /* where it is reached (ezp2p/pond#56): a newer list counts, an older or a bad one doesn't; kept; and moved to only when told */
    {
        puddle_address o[PUDDLE_POND_ADDRESSES_MAX];
        puddle_pond_conn conn;
        CHECK(puddle_ponds_other_addresses(p, pond, 0, o) == 0);
#define AT(seq, list) "{\"id\":" #seq "0,\"kind\":\"pond\",\"data\":{\"addresses\":{\"seq\":" #seq ",\"list\":" list "}}}"
        CHECK(events(p, pond, AT(5, "[\"new.example.org\",\"old.example.org:8443\"]"), 50) == 0);
        CHECK(puddle_ponds_other_addresses(p, pond, 1, o) == 2 && !strcmp(o[0].host, "new.example.org") && o[0].port == 443 && o[1].port == 8443);
        CHECK(puddle_ponds_conn(p, pond, &conn) == -1 || strstr(conn.address.address, "127.0.0.1")); /* not moved by being told */
        CHECK(events(p, pond, AT(4, "[\"older.example.org\"]") "," AT(5, "[\"same.example.org\"]"), 51) == 0);
        CHECK(events(p, pond, AT(6, "[]") "," AT(7, "[\"not an address\"]") "," AT(8, "\"x\"") "," AT(9, "[\"a\",1]"), 52) == 0);
        CHECK(events(p, pond, AT(10, "[\"a:1\",\"b:1\",\"c:1\",\"d:1\",\"e:1\",\"f:1\",\"g:1\",\"h:1\",\"i:1\"]"), 53) == 0); /* too many */
        CHECK(puddle_ponds_other_addresses(p, pond, 1, o) == 2 && !strcmp(o[0].host, "new.example.org"));
        CHECK(puddle_ponds_moved(p, pond, &o[1]) == 0);
        CHECK(puddle_ponds_conn(p, pond, &conn) == 0 && !strcmp(conn.address.host, "old.example.org"));
        CHECK(puddle_ponds_other_addresses(p, pond, 1, o) == 1 && puddle_ponds_other_addresses(p, pond, 0, o) == 1); /* the one it puts first */
        CHECK(puddle_ponds_moved(p, pond, &o[0]) == 0 && puddle_ponds_other_addresses(p, pond, 1, o) == 0 &&
              puddle_ponds_other_addresses(p, pond, 0, o) == 1);
        puddle_ponds_close(p); /* kept, the number too: an older list is still older */
        p = puddle_ponds_open(root, NULL, err, sizeof err);
        CHECK(p && puddle_ponds_conn(p, pond, &conn) == 0 && !strcmp(conn.address.host, "new.example.org"));
        CHECK(events(p, pond, AT(3, "[\"older.example.org\"]"), 54) == 0);
        CHECK(puddle_ponds_other_addresses(p, pond, 0, o) == 1 && !strcmp(o[0].host, "old.example.org"));
        CHECK(puddle_ponds_other_addresses(p, "nobody", 0, o) == 0 && puddle_ponds_moved(p, "nobody", &o[0]) == -1);
    }

    /* its key replaced (pond#58): believed only as its chain says, only ever added to, and kept */
    {
        unsigned char k1[32], k2[32], k3[32], b1[32], b2[32], b3[32], bp[32], pub[32], sk[32], pk[32];
        memset(k1, 1, 32), memset(k2, 2, 32), memset(k3, 3, 32), memset(b1, 4, 32), memset(b2, 5, 32), memset(b3, 6, 32);
        char chain[PP_POND_RECORD_MAX * 3], fork[PP_POND_RECORD_MAX * 3], kh[65], sh[65], pid[PP_ID_LEN + 1], got[PUDDLE_USER_ID_LEN + 1];
        static char info2[16384], body[16384], esc[12288];
        puddle_pond_conn conn;
        puddle_jw jw;
#define KEYS_OF(seed) (pp_ed25519_public(seed, pub), pp_seal_key_from_seed(seed, PP_SEAL_INFO_POND, sk, pk), puddle_hex_encode(pub, 32, kh), puddle_hex_encode(pk, 32, sh))
#define INFO(keys) (puddle_jw_init(&jw, esc, sizeof esc), puddle_jw_string_n(&jw, (keys), strlen(keys)), esc[puddle_jw_finish(&jw)] = '\0', \
        snprintf(info2, sizeof info2, "{\"pond\":{\"id\":\"%s\",\"key\":\"%s\",\"seal_key\":\"%s\",\"name\":\"N\",\"description\":\"\"%s%s},\"protocol\":14,\"features\":[]," \
                 "\"cursor\":0,\"me\":{\"id\":\"%s\",\"profile\":null,\"joined\":1,\"role\":\"member\"},\"channels\":[]}", pid, kh, sh, *(keys) ? ",\"keys\":" : "", \
                 *(keys) ? esc : "", me))
#define CHANGED(keys) (puddle_jw_init(&jw, esc, sizeof esc), puddle_jw_string_n(&jw, (keys), strlen(keys)), esc[puddle_jw_finish(&jw)] = '\0', \
        snprintf(body, sizeof body, "{\"error\":\"key_changed\",\"keys\":%s}", esc), puddle_ponds_key_changed(p, pid, body, strlen(body)))
        KEYS_OF(k1);
        pp_key_id_b32(PP_LABEL_POND, pub, pid);
        INFO("");
        CHECK(puddle_ponds_add(p, &addr, pk, info2, strlen(info2), got) == 0 && !strcmp(got, pid)); /* joined before it had a backup key */
        pp_ed25519_public(b1, bp);
        size_t n1 = pp_pond_chain_start(k1, bp, chain, sizeof chain);
        CHECK(n1 > 0);
        CHECK(CHANGED(chain) == -1); /* the same key: remembered, and no reason to ask again */
        INFO(chain);
        CHECK(puddle_ponds_info(p, pid, info2, strlen(info2), 0) == 0);
        INFO("");
        CHECK(puddle_ponds_info(p, pid, info2, strlen(info2), 0) == -1); /* a Pond that has told its keys doesn't stop */
        /* replaced with the backup key: followed; and kept */
        pp_ed25519_public(b2, bp);
        memcpy(fork, chain, n1 + 1);
        CHECK(pp_pond_chain_next(chain, n1, k1, k2, b1, bp, chain + n1, sizeof chain - n1) > 0);
        CHECK(pp_pond_chain_next(fork, n1, k1, k3, b1, bp, fork + n1, sizeof fork - n1) > 0);
        INFO(chain);
        CHECK(puddle_ponds_info(p, pid, info2, strlen(info2), 0) == -1); /* the key it says isn't the one its chain ends in */
        CHECK(CHANGED(chain) == 0 && CHANGED(chain) == -1);
        KEYS_OF(k2);
        CHECK(puddle_ponds_conn(p, pid, &conn) == 0 && !memcmp(conn.key, pub, 32) && !memcmp(conn.seal_key, pk, 32));
        puddle_ponds_close(p);
        p = puddle_ponds_open(root, NULL, err, sizeof err);
        CHECK(p && puddle_ponds_conn(p, pid, &conn) == 0 && !memcmp(conn.key, pub, 32));
        /* never back to an older chain, nor to another end */
        char one[PP_POND_RECORD_MAX];
        memcpy(one, chain, n1);
        one[n1] = '\0';
        CHECK(CHANGED(one) == -1 && CHANGED(fork) == -1 && CHANGED("nonsense") == -1);
        CHECK(puddle_ponds_conn(p, pid, &conn) == 0 && !memcmp(conn.key, pub, 32));
        KEYS_OF(k3);
        INFO(fork);
        CHECK(puddle_ponds_add(p, &addr, pk, info2, strlen(info2), got) == -1); /* a thief's invite to "the same" Pond */
        KEYS_OF(k2);
        INFO(chain);
        CHECK(puddle_ponds_add(p, &addr, pk, info2, strlen(info2), got) == 0);
        /* locked (pond#60): believed only if the Pond's key, as held, certifies the unlock key and that signs the offer */
        {
            unsigned char useed[32], upub[32], esk[32], epk[32], other[32], uk[32], got_key[32];
            char uh[65], eh[65], ph[65], kid[33], full[65], cert[PP_UNLOCK_SIG_LEN + 1], sig[PP_UNLOCK_SIG_LEN + 1];
            puddle_pond_offer o;
            pp_signer signer;
            memset(useed, 7, 32), memset(esk, 8, 32), memset(other, 9, 32), memset(uk, 10, 32);
            pp_ed25519_public(useed, upub), pp_x25519_public(esk, epk);
            puddle_hex_encode(upub, 32, uh), puddle_hex_encode(epk, 32, eh);
#define OFFER(seed, keys, sign_seed) (pp_ed25519_public(seed, pub), puddle_hex_encode(pub, 32, ph), pp_sha256_hex(pub, 32, full), memcpy(kid, full, 32), kid[32] = '\0', \
        pp_signer_from_seed(&signer, pid, seed), pp_unlock_cert_sign(&signer, upub, cert), pp_unlock_offer_sign(sign_seed, pid, kid, epk, sig), \
        puddle_jw_init(&jw, esc, sizeof esc), puddle_jw_string_n(&jw, (keys), strlen(keys)), esc[puddle_jw_finish(&jw)] = '\0', \
        snprintf(body, sizeof body, "{\"v\":1,\"kid\":\"%s\",\"key\":\"%s\",\"sig\":\"%s\",\"unlock_key\":\"%s\",\"cert\":\"%s\",\"pond_key\":\"%s\",\"keys\":%s}", \
                 kid, eh, sig, uh, cert, ph, esc), puddle_ponds_locked_offer(p, pid, body, strlen(body), &o))
            CHECK(OFFER(k2, chain, useed) == 0 && !strcmp(o.kid, kid) && !memcmp(o.key, epk, 32));
            CHECK(OFFER(k2, chain, other) == -1);  /* not signed by the unlock key */
            CHECK(OFFER(k3, fork, useed) == -1);   /* a thief's end of the chain */
            CHECK(OFFER(k1, one, useed) == -1);    /* its old key, stolen */
            CHECK(OFFER(k1, "", useed) == -1 && OFFER(k3, chain, useed) == -1 && OFFER(other, "", useed) == -1);
            CHECK(puddle_ponds_locked_offer(p, pid, "{}", 2, &o) == -1 && puddle_ponds_locked_offer(p, "nobody", body, strlen(body), &o) == -1);
            CHECK(OFFER(k2, chain, useed) == 0);
            char *at = strstr(body, eh);
            *at = *at == '0' ? '1' : '0'; /* another key to seal to */
            CHECK(puddle_ponds_locked_offer(p, pid, body, strlen(body), &o) == -1);
            /* the key we keep: for the key the Pond has now, and kept */
            CHECK(puddle_ponds_unlock_key(p, pid, NULL, got_key) == -1 && puddle_ponds_set_unlock_key(p, pid, uk) == 0);
            CHECK(OFFER(k2, chain, useed) == 0);
            puddle_ponds_close(p);
            p = puddle_ponds_open(root, NULL, err, sizeof err);
            CHECK(p && puddle_ponds_unlock_key(p, pid, kid, got_key) == 0 && !memcmp(got_key, uk, 32));
            OFFER(k1, one, useed);
            CHECK(puddle_ponds_unlock_key(p, pid, kid, got_key) == -1);
            CHECK(puddle_ponds_set_unlock_key(p, pid, NULL) == 0 && puddle_ponds_unlock_key(p, pid, NULL, got_key) == -1);
            CHECK(!puddle_ponds_doubted(p, pid));
            puddle_ponds_set_status(p, pid, "locked");
            CHECK(puddle_ponds_locked(p, pid) && puddle_ponds_doubted(p, pid));
            puddle_ponds_set_status(p, pid, "connecting");
        }
        /* told in an event too */
        size_t n2 = strlen(chain);
        pp_ed25519_public(b3, bp);
        CHECK(pp_pond_chain_next(chain, n2, k2, k3, b2, bp, chain + n2, sizeof chain - n2) > 0);
        puddle_jw_init(&jw, esc, sizeof esc);
        puddle_jw_string_n(&jw, chain, strlen(chain));
        esc[puddle_jw_finish(&jw)] = '\0';
        snprintf(body, sizeof body, "{\"events\":[{\"id\":1,\"kind\":\"pond\",\"data\":{\"keys\":%s}}],\"cursor\":1}", esc);
        CHECK(puddle_ponds_events(p, pid, body, strlen(body)) == 0);
        KEYS_OF(k3);
        CHECK(puddle_ponds_conn(p, pid, &conn) == 0 && !memcmp(conn.key, pub, 32));
        CHECK(puddle_ponds_remove(p, pid) == 0);
    }

    /* the log, cleaned: its versions, who deleted it, and the files an edit dropped; a bad file id in a version is left out */
    char log[4096];
    snprintf(log, sizeof log,
             "{\"messages\":[{\"id\":3,\"channel\":1,\"author\":\"%s\",\"text\":\"third\",\"ts\":30,\"deleted\":{\"ts\":31,\"by\":\"%s\"},"
             "\"files\":[],\"versions\":[]},"
             "{\"id\":2,\"channel\":1,\"author\":\"%s\",\"text\":\"the frogs!\",\"ts\":20,\"edited\":30,"
             "\"files\":[{\"id\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"name\":\"frog.png\",\"mime\":\"image/png\",\"size\":10,\"removed\":25}],"
             "\"versions\":[{\"text\":\"teh frogs\",\"ts\":20,\"until\":25,\"files\":[\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"../x\"]},"
             "{\"text\":\"the frogs\",\"ts\":25,\"until\":30,\"files\":[]}]}]}",
             them, me, me);
    puddle_jw w;
    puddle_jw_init(&w, buf, sizeof buf);
    CHECK(puddle_ponds_write_log(log, strlen(log), 0, &w, NULL) == 0);
    size_t n = puddle_jw_finish(&w);
    buf[n] = '\0';
    CHECK(strstr(buf, "\"deleted\":{\"ts\":31,\"by\":\"aaaa") && strstr(buf, "\"removed\":[\"0123456789abcdef"));
    CHECK(strstr(buf, "{\"text\":\"teh frogs\",\"ts\":20,\"until\":25,\"files\":[\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"]}"));
    CHECK(!strstr(buf, "../x"));
    CHECK(puddle_ponds_write_log("{\"messages\":7}", 14, 0, &w, NULL) == -1);

    /* ---- replies, reactions and mentions (protocol 15; docs/ponds.md, "Replies, reactions and mentions") ---- */
    /* a reply to ours, with its quote; reactions; and a mention of us, from someone else: counted until the owner sees it */
    snprintf(ev, sizeof ev,
             "{\"id\":20,\"kind\":\"message\",\"data\":{\"id\":10,\"channel\":1,\"author\":\"%s\",\"text\":\"so many frogs <@%s>\",\"ts\":50,"
             "\"reply\":{\"id\":2,\"author\":\"%s\",\"text\":\"the frogs!\",\"files\":1},\"mentions\":{\"members\":[\"%s\",\"../x\"]},"
             "\"reactions\":[{\"emoji\":\"\xF0\x9F\x90\xB8\",\"count\":1,\"members\":[\"%s\"]},{\"emoji\":\"x\",\"count\":1,\"members\":[]}]}}",
             them, me, me, me, me);
    CHECK(events(p, pond, ev, 20) == 0);
    const char *k = kept(p, pond);
    CHECK(strstr(k, "\"reply\":{\"id\":2,\"author\":\"aaaa") && strstr(k, "\"files\":1}"));
    CHECK(strstr(k, "\"mentions\":{\"members\":[\"aaaa") && !strstr(k, "../x"));
    CHECK(strstr(k, "\"reactions\":[{\"emoji\":\"\xF0\x9F\x90\xB8\",\"count\":1,\"members\":[\"aaaa") && !strstr(k, "\"emoji\":\"x\""));
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_ponds_write_list(p, &w);
    buf[puddle_jw_finish(&w)] = '\0';
    CHECK(strstr(buf, "\"name\":\"general\"") && strstr(buf, "\"mentions\":1"));
    /* ours, and @everyone from someone else */
    snprintf(ev, sizeof ev,
             "{\"id\":21,\"kind\":\"message\",\"data\":{\"id\":11,\"channel\":1,\"author\":\"%s\",\"text\":\"@everyone\",\"ts\":51,\"mentions\":{\"everyone\":true}}},"
             "{\"id\":22,\"kind\":\"message\",\"data\":{\"id\":12,\"channel\":1,\"author\":\"%s\",\"text\":\"@everyone\",\"ts\":52,\"mentions\":{\"everyone\":true}}},"
             "{\"id\":23,\"kind\":\"message\",\"data\":{\"id\":13,\"channel\":1,\"author\":\"%s\",\"text\":\"<@&4>\",\"ts\":53,\"mentions\":{\"roles\":[4]}}}",
             me, them, them);
    CHECK(events(p, pond, ev, 23) == 0);
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_ponds_write_list(p, &w);
    buf[puddle_jw_finish(&w)] = '\0';
    CHECK(strstr(buf, "\"mentions\":2")); /* not ours, nor a role we don't hold */

    /* the reactions as they are now */
    CHECK(events(p, pond, "{\"id\":24,\"kind\":\"message_reactions\",\"data\":{\"id\":10,\"channel\":1,\"reactions\":[]}}", 24) == 0);
    CHECK(!strstr(kept(p, pond), "\"reactions\""));
    const char *now = "{\"id\":10,\"channel\":1,\"reactions\":[{\"emoji\":\"\xE2\x9D\xA4\xEF\xB8\x8F\",\"count\":1,\"members\":[\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"]}]}";
    CHECK(puddle_ponds_reacted(p, pond, now, strlen(now)) == 0);
    CHECK(strstr(kept(p, pond), "\"emoji\":\"\xE2\x9D\xA4\xEF\xB8\x8F\""));

    /* the message replied to, edited and then deleted: the quote follows */
    snprintf(ev, sizeof ev, "{\"id\":25,\"kind\":\"message_edited\",\"data\":{\"id\":2,\"channel\":1,\"author\":\"%s\",\"text\":\"frogs, edited\",\"ts\":20,\"edited\":60}}", me);
    CHECK(events(p, pond, ev, 25) == 0);
    CHECK(strstr(kept(p, pond), "\"reply\":{\"id\":2,\"author\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"text\":\"frogs, edited\"}"));
    CHECK(events(p, pond, "{\"id\":26,\"kind\":\"message_deleted\",\"data\":{\"id\":2,\"channel\":1}}", 26) == 0);
    CHECK(strstr(kept(p, pond), "\"reply\":{\"id\":2,\"deleted\":true}") && !strstr(kept(p, pond), "frogs, edited"));

    /* kept on disk, mentions too; seen clears them */
    puddle_ponds_close(p);
    p = puddle_ponds_open(root, NULL, err, sizeof err);
    CHECK(p && strstr(kept(p, pond), "\"reply\":{\"id\":2,\"deleted\":true}"));
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_ponds_write_list(p, &w);
    buf[puddle_jw_finish(&w)] = '\0';
    CHECK(strstr(buf, "\"mentions\":2"));
    CHECK(puddle_ponds_seen(p, pond, 1) == 0 && puddle_ponds_seen(p, pond, 9) == -1);
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_ponds_write_list(p, &w);
    buf[puddle_jw_finish(&w)] = '\0';
    CHECK(strstr(buf, "\"mentions\":0"));

    puddle_ponds_close(p);
    nftw(root, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
    if (failures) {
        fprintf(stderr, "ponds_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("ponds_test: ok\n");
    return 0;
}
