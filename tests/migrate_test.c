/* A data folder brought up to the current format (storage/migrate.h), here one from before encryption at rest: everything
 * ends up encrypted and the same as before, however often and wherever the upgrade is stopped, and schema.json says so. */
#include "core/account.h"
#include "core/account_import.h"
#include "core/backup.h"
#include "core/identity.h"
#include "service/server.h"
#include "storage/files.h"
#include "storage/media.h"
#include "storage/migrate.h"
#include "storage/storage.h"
#include "storage/store.h"

#include <ftw.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static char root[512];
static unsigned char g_hk[32];

static int rm_cb(const char *p, const struct stat *sb, int t, struct FTW *f)
{
    (void)sb; (void)t; (void)f;
    remove(p);
    return 0;
}

static void rm_tree(const char *dir) { nftw(dir, rm_cb, 16, FTW_DEPTH | FTW_PHYS); }

static int64_t ts_of(int day, int hour)
{
    struct tm tm = { .tm_year = 2026 - 1900, .tm_mon = 9, .tm_mday = day, .tm_hour = hour };
    return (int64_t)timegm(&tm) * 1000;
}

static int append(puddle_store *s, const char *chat, int64_t ts, const char *body)
{
    char ev[512], err[256], id[65];
    int n = snprintf(ev, sizeof ev, "{\"type\":\"message\",\"chat\":\"%s\",\"sender\":\"u1\",\"ts\":%lld,\"body\":\"%s\"}", chat,
                     (long long)ts, body);
    return puddle_store_append(s, chat, ev, (size_t)n, "c2ln", 0, id, err, sizeof err);
}

static puddle_storage *open_plain(const char *dir)
{
    puddle_storage_remember_history_key(NULL, NULL);
    char err[256];
    return puddle_storage_open_files(dir, err, sizeof err);
}

static puddle_storage *open_keyed(const char *dir)
{
    puddle_storage *st = open_plain(dir);
    puddle_storage_set_history_key(st, g_hk);
    return st;
}

#define BLOCKED "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbq" /* a user id */
#define FRIEND "ccccccccccccccccccccccccccccccccccccccccccccccccccca"
#define GROUP "ddddddddddddddddddddddddddddddddddddddddddddddddddda" /* a group id, a record's key */
#define POND "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeq"  /* a Pond's id, its folder's name */
#define FILEID "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef" /* a file's id (its hash) */
#define PICTURE "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210" /* a picture's hash */

#define BIG (3 * 1024 * 1024 + 1234) /* streamed, several frames, the last short */

static unsigned char big_byte(size_t i) { return (unsigned char)((i * 7 + i / 1000) & 0xff); }

/* What an install kept before: chats in folders named by their ids, files, a partial download, records, a Pond's log ending
 * in an append that never finished, and what stays in the clear. Then, once it had its key, one more message in a chat that
 * has a day in both folders. */
static void build_before(const char *dir, size_t big)
{
    rm_tree(dir);
    char err[256];
    puddle_storage *st = open_plain(dir);
    puddle_store *s = puddle_store_open_with(st, dir, err, sizeof err);
    CHECK(s != NULL);
    CHECK(append(s, "alice", ts_of(14, 1), "said to alice") == PUDDLE_APPEND_NEW);
    CHECK(append(s, "alice", ts_of(15, 1), "said to alice the day after") == PUDDLE_APPEND_NEW);
    CHECK(append(s, "bobchat", ts_of(14, 2), "said to bob") == PUDDLE_APPEND_NEW);
    CHECK(append(s, "bobchat", ts_of(15, 2), "said to bob later") == PUDDLE_APPEND_NEW);
    unsigned char *b = (unsigned char *)malloc(big);
    for (size_t i = 0; i < big; i++)
        b[i] = big_byte(i);
    CHECK(puddle_blob_put(st, "files/bigfile", b, big) == 0);
    CHECK(puddle_blob_write_at(st, "files/partial/half", 0, b, 65536 * 2) == 0);
    free(b);
    CHECK(puddle_blob_put(st, "media/picture", "picture bytes", 13) == 0);
    CHECK(puddle_record_put(st, "state", "blocks.tsv", BLOCKED "\t1700000000000\n", 67) == 0);
    CHECK(puddle_record_put(st, "people", FRIEND, "{\"name\":\"carol-record\"}", 23) == 0);
    CHECK(puddle_record_put(st, "state", "access-policy", "open\n", 5) == 0);
    CHECK(puddle_record_put(st, "state", "outbox-note", "stays: this device's", 20) == 0);
    CHECK(puddle_blob_put(st, "ponds/p1/1.jsonl", "{\"pond\":\"said in a pond\"}\n{\"pond\":\"cut sho", 44) == 0);
    /* named by what they are: a group's record, a file and its parts, a picture */
    CHECK(puddle_record_put(st, "groups", GROUP, "{\"group\":\"the knitting circle\"}", 31) == 0);
    CHECK(puddle_blob_put(st, "files/" FILEID, "the file's bytes", 16) == 0);
    CHECK(puddle_blob_put(st, "files/" FILEID ".chunks", "hashes", 6) == 0);
    CHECK(puddle_blob_put(st, "files/refs/" FILEID, "made 1\n", 7) == 0);
    CHECK(puddle_blob_put(st, "media/" PICTURE, "a picture's bytes", 17) == 0);
    CHECK(puddle_blob_put(st, "identity/chain.jsonl", "{\"chain\":\"public\"}\n", 19) == 0);
    CHECK(puddle_blob_put(st, "keyring.json", "{\"keyring\":1}", 13) == 0);
    puddle_store_close(s);
    puddle_storage_close(st);

    st = open_keyed(dir);
    s = puddle_store_open_with(st, dir, err, sizeof err);
    CHECK(append(s, "bobchat", ts_of(15, 3), "said to bob once encrypted") == PUDDLE_APPEND_NEW);
    puddle_store_close(s);
    puddle_storage_close(st);
}

static int g_found;
static const char *g_needle;
static int grep_cb(const char *p, const struct stat *sb, int t, struct FTW *f)
{
    (void)f;
    const char *base = strrchr(p, '/') ? strrchr(p, '/') + 1 : p;
    if (strcmp(base, "keyring.json") == 0 || strcmp(base, "chain.jsonl") == 0)
        return 0;
    if (strstr(base, g_needle))
        g_found = 1;
    if (t != FTW_F || sb->st_size <= 0)
        return 0;
    FILE *fp = fopen(p, "rb");
    char *buf = (char *)malloc((size_t)sb->st_size + 1);
    size_t n = fp && buf ? fread(buf, 1, (size_t)sb->st_size, fp) : 0;
    if (fp)
        fclose(fp);
    for (size_t i = 0; buf && i + strlen(g_needle) <= n; i++)
        if (!memcmp(buf + i, g_needle, strlen(g_needle)))
            g_found = 1;
    free(buf);
    return 0;
}

/* is `needle` in a file's name or bytes under `dir`, but the two kept in the clear? */
static int in_the_clear(const char *dir, const char *needle)
{
    g_needle = needle;
    g_found = 0;
    nftw(dir, grep_cb, 16, FTW_PHYS);
    return g_found;
}

static int blob_is(puddle_storage *st, const char *path, const char *want, size_t n)
{
    char *got;
    size_t len;
    int ok = puddle_blob_get(st, path, 0, &got, &len) == 0 && len == n && memcmp(got, want, n) == 0;
    if (ok)
        free(got);
    return ok;
}

static int chat_has(puddle_store *s, const char *chat, size_t count, const char *last)
{
    puddle_event_list l;
    char err[256];
    int ok = puddle_store_tail(s, chat, 50, &l, err, sizeof err) == 0 && l.count == count && strstr(l.items[count - 1].event, last);
    if (ok) {
        for (size_t i = 0; i + 1 < l.count; i++) /* each once */
            for (size_t j = i + 1; j < l.count; j++)
                ok = ok && strcmp(l.items[i].id, l.items[j].id) != 0;
        puddle_event_list_free(&l);
    }
    return ok;
}

static int count_file(void *user, const char *id, puddle_file_state state)
{
    if (!strcmp(id, FILEID) && state == PUDDLE_FILE_WHOLE)
        (*(int *)user)++;
    return 0;
}

/* All encrypted, all there, each once, the chats under their tags. */
static void check_after(const char *dir, size_t big)
{
    char err[256], tag[PUDDLE_TAG_LEN + 1], p[1024];
    puddle_storage *st = open_keyed(dir);
    puddle_store *s = puddle_store_open_with(st, dir, err, sizeof err);
    CHECK(chat_has(s, "alice", 2, "the day after"));
    CHECK(chat_has(s, "bobchat", 3, "once encrypted"));
    CHECK(puddle_store_legacy_chats(s) == 0);
    puddle_store_close(s);
    CHECK(puddle_blob_exists(st, "chats/alice") == 0 && puddle_blob_exists(st, "chats/bobchat") == 0);
    CHECK(puddle_storage_tag(st, "chat", "alice", tag) == 0);
    snprintf(p, sizeof p, "chats/%s/2026-10-14.jsonl", tag);
    CHECK(puddle_blob_exists(st, p) == 1);

    unsigned char *b = (unsigned char *)malloc(big);
    for (size_t i = 0; i < big; i++)
        b[i] = big_byte(i);
    CHECK(puddle_blob_size(st, "files/bigfile") == (int64_t)big);
    CHECK(blob_is(st, "files/bigfile", (const char *)b, big));
    unsigned char piece[65536];
    CHECK(puddle_blob_read_at(st, "files/partial/half", 65536, sizeof piece, piece) == 0 && memcmp(piece, b + 65536, sizeof piece) == 0);
    CHECK(puddle_blob_write_at(st, "files/partial/half", 65536 * 2, b + 65536 * 2, 65536) == 0); /* the download carries on */
    CHECK(puddle_blob_read_at(st, "files/partial/half", 65536 * 2, sizeof piece, piece) == 0 && memcmp(piece, b + 65536 * 2, sizeof piece) == 0);
    free(b);
    CHECK(blob_is(st, "media/picture", "picture bytes", 13));
    char *rec;
    size_t n;
    /* state/, in the account log now (and gone from state/), but what is this device's */
    puddle_account *acct = puddle_account_of(st);
    CHECK(acct != NULL);
    CHECK(puddle_account_get(acct, "block", BLOCKED, &rec, &n) == 0 && !strcmp(rec, "{\"ts\":1700000000000}"));
    free(rec);
    CHECK(puddle_account_get(acct, "person", FRIEND, &rec, &n) == 0 && !strcmp(rec, "{\"name\":\"carol-record\"}"));
    free(rec);
    CHECK(puddle_account_get(acct, "setting", "access-policy", &rec, &n) == 0 && !strcmp(rec, "{\"value\":\"open\"}"));
    free(rec);
    CHECK(puddle_record_get(st, "state", "blocks.tsv", &rec, &n) == 1 && puddle_record_get(st, "people", FRIEND, &rec, &n) == 1);
    CHECK(puddle_record_get(st, "state", "outbox-note", &rec, &n) == 0 && n == 20);
    free(rec);
    CHECK(blob_is(st, "ponds/p1/1.jsonl", "{\"pond\":\"said in a pond\"}\n", 26)); /* without what never finished */
    /* named by tags now: read as before, by what they are */
    CHECK(puddle_record_get(st, "groups", GROUP, &rec, &n) == 0 && strstr(rec, "knitting circle"));
    free(rec);
    puddle_files *fs = puddle_files_open_with(st, err, sizeof err);
    int64_t fsize = 0;
    CHECK(fs && puddle_files_state(fs, FILEID, &fsize, NULL) == PUDDLE_FILE_WHOLE && fsize == 16);
    CHECK(fs && puddle_files_ref_count(fs, FILEID) == 0); /* "made" only */
    int listed = 0; /* still listed, by its id, though its name no longer says it */
    if (fs)
        puddle_files_each(fs, count_file, &listed);
    CHECK(listed == 1);
    if (fs)
        puddle_files_close(fs);
    CHECK(puddle_media_have(st, PICTURE));
    CHECK(puddle_files_legacy_count(st) == 0 && puddle_media_legacy_count(st) == 0 && puddle_record_legacy_count(st) == 0);
    CHECK(puddle_blob_append(st, "ponds/p1/1.jsonl", "{\"pond\":\"next\"}\n", 16) == 0);
    CHECK(blob_is(st, "ponds/p1/1.jsonl", "{\"pond\":\"said in a pond\"}\n{\"pond\":\"next\"}\n", 42));
    puddle_storage_close(st);

    snprintf(p, sizeof p, "%s/keyring.json", dir); /* the two that stay in the clear, as they were */
    struct stat sb;
    CHECK(stat(p, &sb) == 0 && sb.st_size == 13);
    snprintf(p, sizeof p, "%s/identity/chain.jsonl", dir);
    CHECK(stat(p, &sb) == 0 && sb.st_size == 19);
    for (const char *const *w = (const char *const[]){ "said to", "alice", "bobchat", "picture bytes", BLOCKED, FRIEND, "carol-record",
                                                       "said in a pond", GROUP, "knitting circle", FILEID, PICTURE,
                                                       "a picture's bytes", NULL };
         *w; w++) {
        CHECK(!in_the_clear(dir, *w));
        if (in_the_clear(dir, *w))
            fprintf(stderr, "  in the clear: %s\n", *w);
    }
}

static const char *schema_path(const char *dir)
{
    static char p[700];
    snprintf(p, sizeof p, "%s/schema.json", dir);
    return p;
}

/* schema.json, as it is on disk (it is kept in the clear) */
static const char *schema_text(const char *dir)
{
    static char buf[2048];
    buf[0] = '\0';
    FILE *f = fopen(schema_path(dir), "r");
    if (f) {
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = '\0';
        fclose(f);
    }
    return buf;
}

static int schema_is(const char *dir, const char *head, const char *tail)
{
    const char *t = schema_text(dir);
    size_t n = strlen(t), hn = strlen(head), tn = strlen(tail);
    int ok = n >= hn + tn && strncmp(t, head, hn) == 0 && strcmp(t + n - tn, tail) == 0;
    if (!ok)
        fprintf(stderr, "  schema.json: %s", t);
    return ok;
}

struct counter {
    int calls, stop_at, backups;
    char dir[600];
};

static int count_backup(void *user, int to, char *path, size_t pathlen, char *err, size_t errlen)
{
    CHECK(to >= 1 && to <= PUDDLE_SCHEMA_VERSION);
    (void)err;
    (void)errlen;
    struct counter *c = (struct counter *)user;
    c->backups++;
    snprintf(path, pathlen, "%s-before.puddle", c->dir);
    return 0;
}

static int count_progress(void *user, const char *stage, uint64_t done, uint64_t total)
{
    (void)stage;
    struct counter *c = (struct counter *)user;
    CHECK(done <= total);
    return c->stop_at >= 0 && c->calls++ == c->stop_at;
}

static puddle_storage *g_st; /* what run() has open, for import_state */

static int import_state(void *user, int64_t ts, int (*step)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen)
{
    (void)user;
    return puddle_account_import_state(g_st, ts, step, ctx, err, errlen);
}

static int run(const char *dir, struct counter *c, char *backup, size_t blen)
{
    char err[256];
    puddle_storage *st = open_keyed(dir);
    g_st = st;
    puddle_store *s = puddle_store_open_with(st, dir, err, sizeof err);
    puddle_migrate_hooks h = { count_backup, count_progress, import_state, c, NULL, NULL };
    int rc = puddle_migrate(st, s, &h, backup, blen, err, sizeof err);
    if (rc < 0)
        fprintf(stderr, "migrate: %s\n", err);
    puddle_store_close(s);
    puddle_storage_close(st);
    return rc;
}

/* once through: everything encrypted, the backup made first, and done after */
static void test_once(void)
{
    struct counter c = { 0, -1, 0, "" };
    snprintf(c.dir, sizeof c.dir, "%s/once", root);
    build_before(c.dir, BIG);
    CHECK(in_the_clear(c.dir, "said to alice"));     /* the check below would see it */
    char backup[1024];
    CHECK(run(c.dir, &c, backup, sizeof backup) == 0);
    CHECK(c.backups == 1 && strstr(backup, "-before.puddle"));
    check_after(c.dir, BIG);
    CHECK(schema_is(c.dir, "{\"version\":3,\"detected\":0,\"backup\":\"", "-before.puddle\"}\n"));
    CHECK(run(c.dir, &c, backup, sizeof backup) == 0); /* done: nothing again, not even a backup */
    CHECK(c.backups == 1);

    /* started without the key, it writes in the clear: marked, and the next start with it encrypts that (no new backup: the
     * folder is in the current format) */
    puddle_storage *st = open_plain(c.dir);
    puddle_migrate_unkeyed(st);
    CHECK(puddle_migrate_version(st, NULL) == 3);
    CHECK(puddle_blob_put(st, "media/later", "written unlocked", 16) == 0);
    puddle_storage_close(st);
    CHECK(schema_is(c.dir, "{\"version\":3,", ",\"clear\":true}\n"));
    CHECK(run(c.dir, &c, backup, sizeof backup) == 0);
    CHECK(c.backups == 1 && !in_the_clear(c.dir, "written unlocked"));
    CHECK(schema_is(c.dir, "{\"version\":3,\"detected\":0,", "-before.puddle\"}\n"));

    /* a new install: nothing to do, no backup */
    struct counter n = { 0, -1, 0, "" };
    snprintf(n.dir, sizeof n.dir, "%s/new", root);
    puddle_storage *ns = open_keyed(n.dir);
    CHECK(puddle_blob_put(ns, "media/x", "kept encrypted", 14) == 0);
    puddle_storage_close(ns);
    CHECK(run(n.dir, &n, backup, sizeof backup) == 0 && n.backups == 0 && backup[0] == '\0');
    CHECK(schema_is(n.dir, "{\"version\":3,\"detected\":3}\n", ""));

    /* a format newer than this one knows: left alone */
    FILE *f = fopen(schema_path(n.dir), "w");
    fputs("{\"version\":7}\n", f);
    fclose(f);
    CHECK(run(n.dir, &n, backup, sizeof backup) == -1);
    CHECK(schema_is(n.dir, "{\"version\":7}\n", ""));
}

/* Stopped after every step it reports, then run again to the end: always the same, complete, folder; and a stop after the
 * backup doesn't make another. */
static void test_stopped_anywhere(void)
{
    struct counter all = { 0, 1 << 30, 0, "" };
    snprintf(all.dir, sizeof all.dir, "%s/steps", root);
    build_before(all.dir, BIG);
    CHECK(run(all.dir, &all, NULL, 0) == 0);
    int steps = all.calls;
    CHECK(steps >= 8);
    for (int k = 0; k < steps; k++) {
        struct counter c = { 0, k, 0, "" };
        snprintf(c.dir, sizeof c.dir, "%s/stop-%d", root, k);
        build_before(c.dir, BIG);
        CHECK(run(c.dir, &c, NULL, 0) == 1);
        if (c.backups) /* begun: where it got to is written down */
            CHECK(schema_is(c.dir, "{\"version\":", "") && strstr(schema_text(c.dir), "\"detected\":0,\"backup\":\"") &&
                  strstr(schema_text(c.dir), "\"to\":") && strstr(schema_text(c.dir), "\"step\":\""));
        if (strstr(schema_text(c.dir), "\"step\":\"encrypt\"")) { /* and what is left to encrypt, kept encrypted */
            char todo[700];
            snprintf(todo, sizeof todo, "%s/upgrade.todo", c.dir);
            FILE *tf = fopen(todo, "rb");
            char magic[4] = "";
            CHECK(tf && fread(magic, 1, 4, tf) == 4 && memcmp(magic, "PDLB", 4) == 0);
            if (tf)
                fclose(tf);
        }
        struct counter again = { 0, -1, 0, "" };
        snprintf(again.dir, sizeof again.dir, "%s", c.dir);
        CHECK(run(c.dir, &again, NULL, 0) == 0);
        CHECK(c.backups + again.backups == 1);
        if (c.backups + again.backups != 1) fprintf(stderr, "  k=%d of %d: %d + %d\n", k, steps, c.backups, again.backups);
        check_after(c.dir, BIG);
        rm_tree(c.dir);
    }
}

/* Killed at random moments, inside a step too (a write half done), then run to the end. */
static void test_killed(void)
{
    srand((unsigned)time(NULL));
    for (int trial = 0; trial < 12; trial++) {
        char dir[600];
        snprintf(dir, sizeof dir, "%s/kill-%d", root, trial);
        build_before(dir, 24 * 1024 * 1024);
        int kills = 0;
        for (int round = 0; round < 3; round++) {
            pid_t pid = fork();
            if (pid == 0) {
                struct counter c = { 0, -1, 0, "" };
                snprintf(c.dir, sizeof c.dir, "%s", dir);
                _exit(run(dir, &c, NULL, 0) == 0 ? 0 : 1);
            }
            usleep((useconds_t)(rand() % 60000));
            kill(pid, SIGKILL);
            int status;
            waitpid(pid, &status, 0);
            kills += WIFSIGNALED(status);
        }
        struct counter c = { 0, -1, 0, "" };
        snprintf(c.dir, sizeof c.dir, "%s", dir);
        CHECK(run(dir, &c, NULL, 0) == 0);
        check_after(dir, 24 * 1024 * 1024);
        if (trial == 0)
            fprintf(stderr, "killed %d of 3 times part way\n", kills);
        rm_tree(dir);
    }
}

/* A folder the size of a real one: 300 chats of a month each, and 256 MiB of files. */
static void test_large(void)
{
    char dir[600], err[256];
    snprintf(dir, sizeof dir, "%s/large", root);
    rm_tree(dir);
    puddle_storage *st = open_plain(dir);
    puddle_store *s = puddle_store_open_with(st, dir, err, sizeof err);
    char chat[32];
    for (int c = 0; c < 300; c++) {
        snprintf(chat, sizeof chat, "chat%d", c);
        for (int d = 1; d <= 30; d++)
            for (int m = 0; m < 8; m++)
                append(s, chat, ts_of(d, m), "a message of an ordinary length, about as long as most of them are");
    }
    puddle_store_close(s);
    size_t sz = 16 * 1024 * 1024;
    char *b = (char *)malloc(sz);
    for (size_t i = 0; i < sz; i++)
        b[i] = (char)big_byte(i);
    for (int f = 0; f < 16; f++) {
        char p[64];
        snprintf(p, sizeof p, "files/file%d", f);
        CHECK(puddle_blob_put(st, p, b, sz) == 0);
    }
    free(b);
    puddle_storage_close(st);

    struct counter c = { 0, -1, 0, "" };
    snprintf(c.dir, sizeof c.dir, "%s", dir);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(run(dir, &c, NULL, 0) == 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    fprintf(stderr, "300 chats (72000 messages) and 256 MiB of files: %.1f s\n", secs);
    CHECK(secs < 120);
    CHECK(!in_the_clear(dir, "ordinary length"));
    st = open_keyed(dir);
    s = puddle_store_open_with(st, dir, err, sizeof err);
    puddle_event_list l;
    CHECK(puddle_store_tail(s, "chat299", 500, &l, err, sizeof err) == 0 && l.count == 240);
    puddle_event_list_free(&l);
    puddle_store_close(s);
    puddle_storage_close(st);
    rm_tree(dir);
}

/* The Puddle does it at start, with a real backup beside the data folder, and only once it has its key. */
static void test_server(void)
{
    puddle_config cfg;
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.dir, sizeof cfg.dir, "%s/srv/config", root);
    snprintf(cfg.data_dir, sizeof cfg.data_dir, "%s/srv/data", root);
    snprintf(cfg.address, sizeof cfg.address, "127.0.0.1");
    cfg.port = 0;
    char err[512], phrase[PUDDLE_PHRASE_LEN + 1], uid[PUDDLE_USER_ID_LEN + 1];
    puddle_storage_remember_history_key(NULL, NULL);
    puddle_identity *id = puddle_identity_create(cfg.data_dir, phrase, err, sizeof err);
    CHECK(id != NULL);
    puddle_identity_id(id, uid);
    puddle_identity_close(id);
    CHECK(puddle_identity_confirm(cfg.data_dir) == 0);

    puddle_server *srv = puddle_server_create(&cfg, err, sizeof err); /* from before: no key, all in the clear */
    CHECK(srv != NULL);
    if (!srv) {
        fprintf(stderr, "server: %s\n", err);
        return;
    }
    CHECK(append(puddle_server_store(srv), "friendchat", ts_of(20, 9), "said before the update") == PUDDLE_APPEND_NEW);
    puddle_server_destroy(srv);
    CHECK(in_the_clear(cfg.data_dir, "said before the update"));
    {
        puddle_storage *ps = open_plain(cfg.data_dir);
        CHECK(puddle_blob_put(ps, "ponds/" POND "/pond.json", "{}", 2) == 0);
        puddle_storage_close(ps);
    }

    srv = puddle_server_create_unlocked(&cfg, g_hk, err, sizeof err); /* the update, with its key */
    CHECK(srv != NULL);
    char backup[1100];
    snprintf(backup, sizeof backup, "%s-before-encryption.puddle", cfg.data_dir);
    CHECK(srv && strcmp(puddle_server_migration_backup(srv), backup) == 0);
    puddle_backup_info info;
    CHECK(puddle_backup_info_read(backup, &info, err, sizeof err) == 0 && strcmp(info.id, uid) == 0);
    puddle_event_list l;
    CHECK(srv && puddle_store_tail(puddle_server_store(srv), "friendchat", 5, &l, err, sizeof err) == 0 && l.count == 1);
    if (srv && l.count)
        puddle_event_list_free(&l);
    puddle_server_destroy(srv);
    CHECK(!in_the_clear(cfg.data_dir, "said before the update"));
    CHECK(!in_the_clear(cfg.data_dir, "friendchat"));
    CHECK(!in_the_clear(cfg.data_dir, POND)); /* the Pond's folder named by its tag (the server's move_names) */
    CHECK(schema_is(cfg.data_dir, "{\"version\":3,\"detected\":0,", ""));

    /* a folder a newer Puddle has written: this one doesn't start on it */
    FILE *f = fopen(schema_path(cfg.data_dir), "w");
    fputs("{\"version\":4}\n", f);
    fclose(f);
    srv = puddle_server_create_unlocked(&cfg, g_hk, err, sizeof err);
    CHECK(srv == NULL && strstr(err, "newer format"));
    if (srv)
        puddle_server_destroy(srv);
}

int main(void)
{
    const char *base = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s/puddle-migrate-test-%d", base && *base ? base : "/tmp", (int)getpid());
    mkdir(root, 0700);
    for (int i = 0; i < 32; i++)
        g_hk[i] = (unsigned char)(i * 13 + 5);

    test_once();
    test_stopped_anywhere();
    test_killed();
    test_server();
    test_large();

    rm_tree(root);
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    else
        printf("migrate: all passed\n");
    return failures ? 1 : 0;
}
